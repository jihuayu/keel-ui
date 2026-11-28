import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory


UI_TOOL = Path(sys.argv[1]).resolve()
SHOWCASE = Path(sys.argv[2]).resolve()
KEELC = Path(sys.argv[3]).resolve()
SOURCE = SHOWCASE / "main.keel"


def run(*args, expected=0, env=None):
    result = subprocess.run(
        [str(UI_TOOL), *map(str, args)],
        capture_output=True,
        text=True,
        env={**os.environ, "KEELC_BIN": str(KEELC), **(env or {})},
        timeout=60,
    )
    assert result.returncode == expected, (args, result.stdout, result.stderr)
    return result


def main():
    assert SOURCE.is_file()
    with TemporaryDirectory(prefix="keel-showcase-") as work:
        temp = Path(work)
        hir_path = temp / "showcase.jsonl"
        schema_path = temp / "showcase.schema.jsonl"
        checked = run(
            "check", SOURCE,
            f"--emit-view-hir={hir_path}",
            f"--emit-state-schemas={schema_path}",
            "--format=json",
        )
        assert checked.stdout.strip() in ("", "{}", '{"diagnostics":[]}'), checked.stdout

        units = [json.loads(line) for line in hir_path.read_text().splitlines() if line]
        unit, = units
        assert unit["module"] == "examples.showcase"
        assert unit["fn_name"] == "showcase"
        assert len(unit["field_imports"]) == 5
        assert len(unit["callback_imports"]) == 6

        nodes = [node for template in unit["templates"] for node in template["nodes"]]
        assert any(node["primitive"] == 6 for node in nodes), "Canvas/GPU primitives missing"
        assert any(node["primitive"] == 5 for node in nodes), "interactive input missing"
        assert any(
            prop["property_id"] == 33 for node in nodes for prop in node["props"]
        ), "shader source missing"
        assert any(node["event_bindings"] for node in nodes), "interactive callbacks missing"
        assert any(node["rx_bindings"] for node in nodes), "reactive bindings missing"

        schemas = [json.loads(line) for line in schema_path.read_text().splitlines() if line]
        assert len(schemas) == 1
        assert "ShowcaseState" in json.dumps(schemas[0]), schemas[0]

        web = temp / "web"
        run("build", SOURCE, "--target=web", "-o", web)
        html = (web / "index.html").read_text()
        css = (web / "app.css").read_text()
        assert "Keel UI Showcase" in html
        assert "Ship the perceptual review." in html
        assert "Canvas · Shader · GpuView" in html
        assert "data-keel-on-click=" in html
        assert "data-keel-on-input=" in html
        assert "data-keel-wgsl=" in html
        assert "<canvas" in html
        assert (web / "keel-ui-shader.mjs").is_file()
        assert (web / "app.css").is_file() and "display:flex" in css
        assert any(web.glob("*.kview")), "web build did not emit a KView module"

        dev = run(
            "dev", SHOWCASE, "--once", "--agent-stream",
            env={"KEEL_CACHE_DIR": str(temp / ".keel-cache")},
        )
        assert json.loads(dev.stdout)["event"] == "dev_ready", dev.stdout

        native = subprocess.run(
            [str(KEELC), "run", str(SOURCE)],
            capture_output=True,
            text=True,
            env={**os.environ, "KEEL_CACHE_DIR": str(temp / ".keel-cache")},
            timeout=60,
        )
        assert native.returncode == 0, (native.stdout, native.stderr)
        assert native.stdout.splitlines() == [
            "Live count: 12",
            "Runtime: Paused",
            "Surface: Canvas",
            "Note: Ship the perceptual review.",
            "Live count: 13",
            "Runtime: Running",
            "Surface: ShaderView",
            "Note: Reviewed",
        ], native.stdout


if __name__ == "__main__":
    main()
