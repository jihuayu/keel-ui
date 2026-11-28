#include "prepared_text_platform.hpp"
#include "prepared_text_coretext.hpp"

#import <Foundation/Foundation.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace kovar::ui {

CTFontRef create_coretext_font(uint32_t token, CGFloat size, FontVariantNumeric numeric) {
    if (!std::isfinite(size) || size <= 0) throw std::invalid_argument("invalid UI font size");
    CTFontUIFontType type = kCTFontUIFontSystem;
    // FontToken.TitleMd, TitleLg, and Mono in x/ui/style.kova.
    if (token == 2 || token == 3) type = kCTFontUIFontEmphasizedSystem;
    if (token == 4) type = kCTFontUIFontUserFixedPitch;
    CTFontRef font = CTFontCreateUIFontForLanguage(type, size, nullptr);
    if (!font) font = CTFontCreateWithName(CFSTR("Helvetica"), size, nullptr);
    if (numeric == FontVariantNumeric::Normal) return font;
    NSDictionary* feature = @{
        (__bridge NSString*)kCTFontFeatureTypeIdentifierKey : @(kNumberSpacingType),
        (__bridge NSString*)kCTFontFeatureSelectorIdentifierKey : @(kMonospacedNumbersSelector),
    };
    NSDictionary* attributes = @{(__bridge NSString*)kCTFontFeatureSettingsAttribute : @[feature]};
    CTFontDescriptorRef descriptor = CTFontDescriptorCreateWithAttributes(
        (__bridge CFDictionaryRef)attributes);
    CTFontRef tabular = CTFontCreateCopyWithAttributes(font, size, nullptr, descriptor);
    CFRelease(descriptor);
    if (!tabular) return font;
    CFRelease(font);
    return tabular;
}

PreparedTextHandle shape_platform_text(std::string_view text, uint32_t font_token,
                                       float font_size, float width, FontVariantNumeric numeric) {
    auto prepared = std::make_shared<PreparedText>();
    prepared->format = PreparedTextFormat::CoreText;
    if (text.empty()) return prepared;
    @autoreleasepool {
        NSString* string = [[NSString alloc] initWithBytes:text.data() length:text.size()
                                                 encoding:NSUTF8StringEncoding];
        if (!string) return {};
        CTFontRef font = create_coretext_font(font_token, font_size, numeric);
        NSMutableDictionary* attributes = [@{
            (__bridge NSString*)kCTFontAttributeName : (__bridge id)font,
            (__bridge NSString*)kCTForegroundColorFromContextAttributeName : @YES,
        } mutableCopy];
        if (numeric == FontVariantNumeric::TabularNums) {
            attributes[(__bridge NSString*)kCTKernAttributeName] = @0;
            attributes[(__bridge NSString*)kCTLigatureAttributeName] = @0;
        }
        const auto empty_height = CTFontGetAscent(font) + CTFontGetDescent(font) + CTFontGetLeading(font);
        CFRelease(font);

        auto lines = std::make_shared<CoreTextLines>();
        auto& result = prepared->bounds;
        const auto add_line = [&](CTLineRef line, bool wrapped) {
            CGFloat ascent, descent, leading;
            double advance = CTLineGetTypographicBounds(line, &ascent, &descent, &leading);
            // CoreText includes the space consumed at a soft break in the advance.
            if (wrapped) advance -= CTLineGetTrailingWhitespaceWidth(line);
            result.w = std::max(result.w, static_cast<float>(advance));
            if (result.lines == 0) prepared->first_baseline = static_cast<float>(ascent);
            lines->push_back({std::shared_ptr<const void>(line, CFRelease), result.h + ascent});
            result.h += static_cast<float>(ascent + descent + leading);
            ++result.lines;
        };
        for (NSUInteger start = 0, end = 0; start < string.length; start = end) {
            NSUInteger contents_end;
            [string getLineStart:nullptr end:&end contentsEnd:&contents_end forRange:NSMakeRange(start, 0)];
            NSString* paragraph = [string substringWithRange:NSMakeRange(start, contents_end - start)];
            if (paragraph.length == 0) {
                if (result.lines == 0) prepared->first_baseline = static_cast<float>(CTFontGetAscent(font));
                result.h += static_cast<float>(empty_height);
                ++result.lines;
            } else {
                NSAttributedString* attributed = [[NSAttributedString alloc] initWithString:paragraph
                                                                               attributes:attributes];
                auto chars = (__bridge CFAttributedStringRef)attributed;
                if (!std::isfinite(width)) {
                    add_line(CTLineCreateWithAttributedString(chars), false);
                } else {
                    CTTypesetterRef typesetter = CTTypesetterCreateWithAttributedString(chars);
                    const auto length = static_cast<CFIndex>(paragraph.length);
                    for (CFIndex pos = 0; pos < length;) {
                        auto count = CTTypesetterSuggestLineBreak(typesetter, pos, std::max(0.0f, width));
                        if (count == 0) {
                            count = [paragraph rangeOfComposedCharacterSequenceAtIndex:pos].length;
                        }
                        add_line(CTTypesetterCreateLine(typesetter, CFRangeMake(pos, count)),
                                 pos + count < length);
                        pos += count;
                    }
                    CFRelease(typesetter);
                }
            }
            if (end == string.length && end != contents_end) {
                result.h += static_cast<float>(empty_height);
                ++result.lines;
            }
        }
        prepared->platform_runs = std::move(lines);
        return prepared;
    }
}

} // namespace kovar::ui
