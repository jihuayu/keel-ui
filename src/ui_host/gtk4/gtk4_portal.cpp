#include "keel/ui_host/gtk4_host.hpp"

#include <algorithm>
#include <utility>

#if defined(KEEL_HAVE_GTK4)
#include <gtk/gtk.h>
#endif

namespace keel::ui_host {
namespace {

constexpr std::string_view kAppearanceNamespace = "org.freedesktop.appearance";

template <class T>
const T* portal_value(const Gtk4PortalSettings& settings, std::string_view key) {
    const auto found = settings.values.find(key);
    return found == settings.values.end() ? nullptr : std::get_if<T>(&found->second);
}

#if defined(KEEL_HAVE_GTK4)
constexpr auto kPortalService = "org.freedesktop.portal.Desktop";
constexpr auto kPortalPath = "/org/freedesktop/portal/desktop";
constexpr auto kSettingsInterface = "org.freedesktop.portal.Settings";

template <class T>
auto take_object(T* object) {
    return std::unique_ptr<T, decltype(&g_object_unref)>(object, g_object_unref);
}

auto take_variant(GVariant* variant) {
    return std::unique_ptr<GVariant, decltype(&g_variant_unref)>(variant, g_variant_unref);
}

std::optional<Gtk4PortalValue> decode_setting(GVariant* value) {
    if (g_variant_is_of_type(value, G_VARIANT_TYPE_UINT32)) return g_variant_get_uint32(value);
    if (g_variant_is_of_type(value, G_VARIANT_TYPE_INT32)) return g_variant_get_int32(value);
    if (g_variant_is_of_type(value, G_VARIANT_TYPE_BOOLEAN)) return bool(g_variant_get_boolean(value));
    if (g_variant_is_of_type(value, G_VARIANT_TYPE_DOUBLE)) return g_variant_get_double(value);
    if (g_variant_is_of_type(value, G_VARIANT_TYPE_STRING)) {
        return std::string(g_variant_get_string(value, nullptr));
    }
    if (g_variant_is_of_type(value, G_VARIANT_TYPE("(ddd)"))) {
        std::array<double, 3> rgb{};
        g_variant_get(value, "(ddd)", &rgb[0], &rgb[1], &rgb[2]);
        return rgb;
    }
    return std::nullopt;
}

void append_uri(Gtk4FileDialogResult& result, GFile* file) {
    if (!file) return;
    const auto owned_file = take_object(file);
    std::unique_ptr<char, decltype(&g_free)> uri(g_file_get_uri(file), g_free);
    if (uri) result.uris.emplace_back(uri.get());
}

void append_uris(Gtk4FileDialogResult& result, GListModel* files) {
    if (!files) return;
    const auto owned_files = take_object(files);
    const auto count = g_list_model_get_n_items(files);
    for (guint i = 0; i < count; ++i) {
        append_uri(result, G_FILE(g_list_model_get_item(files, i)));
    }
}

#if GTK_CHECK_VERSION(4, 10, 0)
struct FileOperation {
    Gtk4FileDialogMode mode;
    Gtk4FileDialogCompletion complete;
};

void file_dialog_finished(GObject* dialog, GAsyncResult* response, gpointer data) {
    const std::unique_ptr<FileOperation> operation(static_cast<FileOperation*>(data));
    auto* chooser = GTK_FILE_DIALOG(dialog);
    Gtk4FileDialogResult result{.status = Gtk4PortalStatus::Success};
    GError* error = nullptr;
    using enum Gtk4FileDialogMode;
    switch (operation->mode) {
    case Open:
        append_uri(result, gtk_file_dialog_open_finish(chooser, response, &error));
        break;
    case OpenMultiple:
        append_uris(result, gtk_file_dialog_open_multiple_finish(chooser, response, &error));
        break;
    case Save:
        append_uri(result, gtk_file_dialog_save_finish(chooser, response, &error));
        break;
    case SelectFolder:
        append_uri(result, gtk_file_dialog_select_folder_finish(chooser, response, &error));
        break;
    }
    const std::unique_ptr<GError, decltype(&g_error_free)> owned_error(error, g_error_free);
    if (error && (g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED) ||
                  g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_CANCELLED) ||
                  g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))) {
        result.status = Gtk4PortalStatus::Cancelled;
    } else if (error || result.uris.empty()) {
        result.status = Gtk4PortalStatus::Error;
        result.error = error ? error->message : "GTK file chooser returned no files";
    }
    operation->complete(std::move(result));
}
#else
void native_file_chooser_finished(GtkNativeDialog* dialog, int response, gpointer data) {
    const auto owned_dialog = take_object(dialog);
    const std::unique_ptr<Gtk4FileDialogCompletion> complete(static_cast<Gtk4FileDialogCompletion*>(data));
    Gtk4FileDialogResult result{.status = Gtk4PortalStatus::Cancelled};
    if (response == GTK_RESPONSE_ACCEPT) {
        append_uris(result, gtk_file_chooser_get_files(GTK_FILE_CHOOSER(dialog)));
        result.status = Gtk4PortalStatus::Success;
        if (result.uris.empty()) {
            result.status = Gtk4PortalStatus::Error;
            result.error = "GTK file chooser returned no files";
        }
    }
    (*complete)(std::move(result));
}
#endif

class NativePortalBackend final : public Gtk4PortalBackend {
public:
    explicit NativePortalBackend(GDBusConnection* connection)
        : connection_(take_object(connection ? G_DBUS_CONNECTION(g_object_ref(connection)) : nullptr)) {}

    void choose_file(Gtk4FileDialogRequest request, GtkWidget* parent,
                     Gtk4FileDialogCompletion completion) override {
#if GTK_CHECK_VERSION(4, 10, 0)
        if (parent) {
            const auto chooser = take_object(gtk_file_dialog_new());
            auto* window = GTK_WINDOW(parent);
            gtk_file_dialog_set_modal(chooser.get(), TRUE);
            if (!request.title.empty()) gtk_file_dialog_set_title(chooser.get(), request.title.c_str());
            if (!request.initial_folder_uri.empty()) {
                const auto folder = take_object(g_file_new_for_uri(request.initial_folder_uri.c_str()));
                gtk_file_dialog_set_initial_folder(chooser.get(), folder.get());
            }
            if (request.mode == Gtk4FileDialogMode::Save && !request.suggested_name.empty()) {
                gtk_file_dialog_set_initial_name(chooser.get(), request.suggested_name.c_str());
            }

            // GtkFileDialog uses the GTK native chooser, which selects the
            // XDG FileChooser portal when the platform requires it.
            using enum Gtk4FileDialogMode;
            auto operation = std::make_unique<FileOperation>(
                FileOperation{request.mode, std::move(completion)});
            switch (request.mode) {
            case Open:
                gtk_file_dialog_open(chooser.get(), window, nullptr, file_dialog_finished, operation.release());
                return;
            case OpenMultiple:
                gtk_file_dialog_open_multiple(chooser.get(), window, nullptr, file_dialog_finished, operation.release());
                return;
            case Save:
                gtk_file_dialog_save(chooser.get(), window, nullptr, file_dialog_finished, operation.release());
                return;
            case SelectFolder:
                gtk_file_dialog_select_folder(chooser.get(), window, nullptr, file_dialog_finished, operation.release());
                return;
            }
            operation->complete({.status = Gtk4PortalStatus::Error, .error = "invalid GTK file chooser mode"});
            return;
        }
#else
        if (parent) {
            using enum Gtk4FileDialogMode;
            GtkFileChooserAction action;
            switch (request.mode) {
            case Open:
            case OpenMultiple:
                action = GTK_FILE_CHOOSER_ACTION_OPEN;
                break;
            case Save:
                action = GTK_FILE_CHOOSER_ACTION_SAVE;
                break;
            case SelectFolder:
                action = GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER;
                break;
            default:
                completion({.status = Gtk4PortalStatus::Error, .error = "invalid GTK file chooser mode"});
                return;
            }

            auto pending = std::make_unique<Gtk4FileDialogCompletion>(std::move(completion));
            const char* title = request.title.empty() ? nullptr : request.title.c_str();
            auto* chooser = gtk_file_chooser_native_new(title, GTK_WINDOW(parent), action, nullptr, nullptr);
            auto* dialog = GTK_NATIVE_DIALOG(chooser);
            gtk_native_dialog_set_modal(dialog, TRUE);
            gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(chooser), request.mode == OpenMultiple);
            if (!request.initial_folder_uri.empty()) {
                const auto folder = take_object(g_file_new_for_uri(request.initial_folder_uri.c_str()));
                gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(chooser), folder.get(), nullptr);
            }
            if (request.mode == Save && !request.suggested_name.empty()) {
                gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(chooser), request.suggested_name.c_str());
            }
            // The response handler releases the chooser's initial reference.
            g_signal_connect(dialog, "response", G_CALLBACK(native_file_chooser_finished), pending.release());
            gtk_native_dialog_show(dialog);
            return;
        }
#endif
        completion({});
    }

    Gtk4PortalSettings read_settings(std::string_view name_space) override {
        const std::string name(name_space);
        if (name.empty() || name.find('\0') != std::string::npos || !g_utf8_validate(name.c_str(), -1, nullptr)) {
            return {.status = Gtk4PortalStatus::Error, .error = "invalid XDG settings namespace"};
        }

        GError* error = nullptr;
        auto bus = take_object(connection_ ? G_DBUS_CONNECTION(g_object_ref(connection_.get()))
                                          : g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error));
        if (!bus) {
            const std::unique_ptr<GError, decltype(&g_error_free)> owned_error(error, g_error_free);
            return {.status = Gtk4PortalStatus::Unavailable,
                    .error = error ? error->message : "D-Bus session bus unavailable"};
        }

        const auto* destination = g_dbus_connection_get_unique_name(bus.get()) ? kPortalService : nullptr;
        const char* namespaces[] = {name.c_str(), nullptr};
        const auto reply = take_variant(g_dbus_connection_call_sync(
            bus.get(), destination, kPortalPath, kSettingsInterface, "ReadAll",
            g_variant_new("(^as)", namespaces), G_VARIANT_TYPE("(a{sa{sv}})"),
            G_DBUS_CALL_FLAGS_NONE, 1500, nullptr, &error));
        const std::unique_ptr<GError, decltype(&g_error_free)> owned_error(error, g_error_free);
        if (!reply) {
            const auto unavailable = g_error_matches(error, G_DBUS_ERROR, G_DBUS_ERROR_SERVICE_UNKNOWN) ||
                                     g_error_matches(error, G_DBUS_ERROR, G_DBUS_ERROR_NAME_HAS_NO_OWNER) ||
                                     g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CLOSED);
            return {.status = unavailable ? Gtk4PortalStatus::Unavailable : Gtk4PortalStatus::Error,
                    .error = error ? error->message : "XDG Settings portal did not reply"};
        }

        Gtk4PortalSettings settings{.status = Gtk4PortalStatus::Success};
        const auto by_namespace = take_variant(g_variant_get_child_value(reply.get(), 0));
        const auto values = take_variant(g_variant_lookup_value(by_namespace.get(), name.c_str(),
                                                               G_VARIANT_TYPE_VARDICT));
        if (!values) return settings;

        GVariantIter iter;
        g_variant_iter_init(&iter, values.get());
        const char* key = nullptr;
        GVariant* value = nullptr;
        while (g_variant_iter_next(&iter, "{&sv}", &key, &value)) {
            const auto owned = take_variant(value);
            if (auto decoded = decode_setting(value)) {
                settings.values.insert_or_assign(key, std::move(*decoded));
            }
        }
        return settings;
    }

private:
    std::unique_ptr<GDBusConnection, decltype(&g_object_unref)> connection_;
};
#endif

} // namespace

Gtk4Appearance Gtk4NativeHost::portal_appearance() const {
    const auto settings = read_portal_settings(kAppearanceNamespace);
    Gtk4Appearance appearance;
    if (settings.status != Gtk4PortalStatus::Success) return appearance;

    if (const auto* scheme = portal_value<uint32_t>(settings, "color-scheme")) {
        if (*scheme == 1) appearance.color_scheme = Gtk4ColorScheme::Dark;
        else if (*scheme == 2) appearance.color_scheme = Gtk4ColorScheme::Light;
    }
    if (const auto* rgb = portal_value<std::array<double, 3>>(settings, "accent-color");
        rgb && std::ranges::all_of(*rgb, [](double channel) { return channel >= 0 && channel <= 1; })) {
        appearance.accent_color = *rgb;
    }
    if (const auto* contrast = portal_value<uint32_t>(settings, "contrast")) {
        appearance.high_contrast = *contrast == 1;
    }
    if (const auto* motion = portal_value<uint32_t>(settings, "reduced-motion")) {
        appearance.reduced_motion = *motion == 1;
    }
    return appearance;
}

#if defined(KEEL_HAVE_GTK4)
std::shared_ptr<Gtk4PortalBackend> make_gtk4_portal_backend(GDBusConnection* connection) {
    return std::make_shared<NativePortalBackend>(connection);
}
#endif

} // namespace keel::ui_host
