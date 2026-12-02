#!/usr/bin/env python3
"""Generate the Doxyfile and the Breathe API reference pages.

A library opts in by adding ``api_docs.yml`` to its root (and can opt out
without deleting the file by setting ``enabled: false``). This script:

* discovers every enabled ``libraries/*/api_docs.yml``,
* at ``config-inited`` writes ``docs/Doxyfile`` with the public headers,
* at ``builder-inited`` normalizes Doxygen XML in ``xml_in/`` and writes
  ``docs/en/api_reference/<name>.rst`` with Breathe directives,
* at ``source-read`` populates ``libraries/index.rst`` across freeform flat and
  multi-page library layouts and nests each generated API reference page under
  its library in the sidebar toctree.

esp-docs keeps ownership of running Doxygen, the warning log, and the
``esp-docs`` Breathe project. We do not use its ``inc/*.inc`` generator: it is
C-oriented and emits nested C++ classes twice and unqualified free operators.
The generated Doxyfile and reference pages are gitignored.

    python docs/generate_api_docs.py   # write Doxyfile for inspection
"""

from __future__ import annotations

import fnmatch
import re
import xml.etree.ElementTree as ET
from pathlib import Path

import yaml

IDENT = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
RST_ADORN = set("=-`:.'\"~^_*+#<>")
LIBRARIES_TOCTREE_DIRECTIVE = ".. libraries-toctree::"
DISABLED_API_DOC_RE_CACHE: dict[str, re.Pattern[str]] = {}

DOCS = Path(__file__).resolve().parent
REPO = DOCS.parent
EN_DIR = DOCS / "en"
API_DIR = EN_DIR / "api_reference"
LIBRARIES_DIR = EN_DIR / "libraries"
CONFIG_NAME = "api_docs.yml"
DOXYFILE = DOCS / "Doxyfile"


def is_under(path: Path, base: Path) -> bool:
    path = path.resolve()
    base = base.resolve()
    return path == base or base in path.parents


def _clean_docname(raw: str) -> str:
    doc = raw.strip().lstrip("/")
    if doc.endswith(".rst"):
        doc = doc[:-4]
    return doc


def discover_configs() -> tuple[list[dict], dict[str, dict]]:
    libraries = []
    disabled: dict[str, dict] = {}
    names = set()
    for config_path in sorted((REPO / "libraries").glob(f"*/{CONFIG_NAME}")):
        cfg = yaml.safe_load(config_path.read_text()) or {}
        base = config_path.parent
        name = cfg.get("name", base.name.lower())
        enabled = cfg.get("enabled", True)
        if not isinstance(enabled, bool):
            raise SystemExit(f"{config_path}: 'enabled' must be a boolean")
        if not enabled:
            disabled[name] = {"name": name, "display": cfg.get("display", base.name), "config_path": config_path}
            continue
        if name in names:
            raise SystemExit(f"duplicate API reference name '{name}' in {config_path}")
        names.add(name)
        if not cfg.get("inputs"):
            raise SystemExit(f"{config_path}: inputs is required")
        explicit_doc = cfg.get("doc")
        if explicit_doc is not None and not isinstance(explicit_doc, str):
            raise SystemExit(f"{config_path}: 'doc' must be a string")
        cfg.update(
            {
                "name": name,
                "title": cfg.get("title", f"{base.name} API"),
                "display": cfg.get("display", base.name),
                "doc": _clean_docname(explicit_doc) if explicit_doc else None,
                "base": base,
                "config_path": config_path,
                "inputs_abs": [((base / p).resolve()) for p in cfg["inputs"]],
                "excludes_abs": [((base / p).resolve()) for p in cfg.get("excludes", [])],
                "exclude_patterns": cfg.get("exclude_patterns", []),
            }
        )
        libraries.append(cfg)
    return libraries, disabled


def discover_libraries() -> list[dict]:
    libraries, _ = discover_configs()
    return libraries


def resolve_entry_doc(
    name: str,
    srcdir: Path = EN_DIR,
    explicit_doc: str | None = None,
    config_path: Path | None = None,
) -> str | None:
    """Resolve the root narrative docname (relative to ``srcdir``) for a library."""
    if explicit_doc:
        doc = _clean_docname(explicit_doc)
        if not (srcdir / f"{doc}.rst").is_file():
            where = f" in {config_path}" if config_path else ""
            raise SystemExit(f"configured doc '{explicit_doc}'{where} does not exist under {srcdir}")
        return doc

    candidates = (
        f"libraries/{name}",
        f"libraries/{name}/index",
        f"libraries/{name}/{name}",
        f"libraries/{name}/overview",
    )
    for candidate in candidates:
        if (srcdir / f"{candidate}.rst").is_file():
            return candidate

    subdir = srcdir / "libraries" / name
    if subdir.is_dir():
        rst_files = sorted(subdir.glob("*.rst"))
        if len(rst_files) == 1:
            return f"libraries/{name}/{rst_files[0].stem}"
    return None


def discover_libraries_index_entries(srcdir: Path, enabled_libs: list[dict]) -> list[str]:
    """Return sorted toctree entries for ``libraries/index.rst``."""
    lib_root = srcdir / "libraries"
    api_by_name = {lib["name"]: lib for lib in enabled_libs}
    slugs: set[str] = set()
    if lib_root.is_dir():
        for path in lib_root.glob("*.rst"):
            if path.stem != "index":
                slugs.add(path.stem)
        for path in lib_root.iterdir():
            if path.is_dir() and not path.name.startswith((".", "_")):
                slugs.add(path.name)

    entries: dict[str, str] = {}
    for slug in sorted(slugs, key=str.lower):
        lib = api_by_name.get(slug)
        doc = resolve_entry_doc(
            slug,
            srcdir=srcdir,
            explicit_doc=lib.get("doc") if lib else None,
            config_path=lib.get("config_path") if lib else None,
        )
        if not doc:
            continue
        entries[slug] = doc[len("libraries/") :] if doc.startswith("libraries/") else f"/{doc}"

    for lib in enabled_libs:
        doc = resolve_entry_doc(lib["name"], srcdir=srcdir, explicit_doc=lib.get("doc"), config_path=lib["config_path"])
        if doc is None:
            entries[lib["name"]] = f"{lib['display']} </api_reference/{lib['name']}>"

    return [entries[key] for key in sorted(entries, key=str.lower)]


def is_excluded(path: Path, lib: dict) -> bool:
    if any(is_under(path, excluded) for excluded in lib["excludes_abs"]):
        return True
    try:
        relative = path.resolve().relative_to(REPO).as_posix()
    except ValueError:
        relative = path.as_posix()
    return any(fnmatch.fnmatch(relative, p) or fnmatch.fnmatch(path.name, p) for p in lib["exclude_patterns"])


def library_headers(lib: dict) -> list[Path]:
    headers = set()
    for base in lib["inputs_abs"]:
        if base.is_file() and base.suffix == ".h":
            headers.add(base.resolve())
        elif base.is_dir():
            headers.update(p.resolve() for p in base.rglob("*.h"))

    out = [header for header in sorted(headers) if not is_excluded(header, lib)]
    out.sort(key=lambda p: p.relative_to(REPO).as_posix())
    return out


def project_path(path: Path) -> str:
    try:
        return "$(PROJECT_PATH)/" + path.resolve().relative_to(REPO).as_posix()
    except ValueError:
        return str(path)


def write_doxyfile(libraries: list[dict]) -> None:
    headers = []
    for lib in libraries:
        headers += library_headers(lib)
    seen = {}
    for header in headers:
        if header.stem in seen:
            raise SystemExit(f"duplicate header basename '{header.stem}' in {seen[header.stem]} and {header}")
        seen[header.stem] = header

    if headers:
        lines = ["INPUT = \\"]
        for index, header in enumerate(headers):
            suffix = " \\" if index < len(headers) - 1 else ""
            lines.append(f"    {project_path(header)}{suffix}")
    else:
        lines = ["INPUT ="]
    lines += [
        "",
        "OUTPUT_DIRECTORY = .",
        # esp-docs derives XML file names from the header name with uppercase
        # preserved; macOS/Windows default to the lowercase scheme.
        "CASE_SENSE_NAMES = YES",
        "GENERATE_XML = YES",
        "XML_OUTPUT = xml",
        "XML_PROGRAMLISTING = NO",
        "GENERATE_HTML = NO",
        "GENERATE_LATEX = NO",
        "RECURSIVE = NO",
        "FILE_PATTERNS = *.h",
        "EXTRACT_ALL = NO",
        "EXTRACT_PRIVATE = NO",
        "EXTRACT_STATIC = NO",
        "HIDE_UNDOC_MEMBERS = YES",
        "ENABLE_PREPROCESSING = NO",
        "QUIET = YES",
        "WARNINGS = NO",
        "WARN_IF_UNDOCUMENTED = NO",
        "WARN_IF_DOC_ERROR = NO",
        "WARN_IF_INCOMPLETE_DOC = NO",
        "WARN_NO_PARAMDOC = NO",
        "WARN_IF_UNDOC_ENUM_VAL = NO",
    ]

    DOXYFILE.write_text("\n".join(lines) + "\n")


def normalize_doxygen_typedef_xml(xml_dir: Path) -> None:
    """Fix Doxygen 1.18+ function-pointer typedef XML for Breathe.

    Doxygen 1.18 emits ``<type>ret(*)</type>`` + ``<argsstring>(params)</argsstring>``
    instead of ``<type>ret(*</type>`` + ``<argsstring>)(params)</argsstring>``,
    causing Breathe to assemble ``ret(*) Name (params)`` which Sphinx's C++
    domain parser rejects.
    """
    for path in xml_dir.glob("*.xml"):
        if path.name in ("index.xml", "Doxyfile.xml"):
            continue
        tree = ET.parse(path)
        changed = False
        for member in tree.getroot().iter("memberdef"):
            if member.get("kind") != "typedef":
                continue
            type_el = member.find("type")
            args_el = member.find("argsstring")
            if type_el is None or args_el is None:
                continue
            args_text = args_el.text or ""
            if not args_text.startswith("("):
                continue
            if len(type_el) == 0:
                raw = type_el.text or ""
                trimmed = raw.rstrip()
                if trimmed.endswith("(*)"):
                    type_el.text = trimmed[:-1]
                    args_el.text = ")" + args_text
                    changed = True
            else:
                last = type_el[-1]
                raw = last.tail or ""
                trimmed = raw.rstrip()
                if trimmed.endswith("(*)"):
                    last.tail = trimmed[:-1]
                    args_el.text = ")" + args_text
                    changed = True
        if changed:
            tree.write(path, encoding="utf-8", xml_declaration=True)


def _location_path(location: ET.Element | None) -> Path | None:
    if location is None:
        return None
    raw = location.get("file", "")
    if not raw:
        return None
    return Path(raw).resolve()


def compounds(xml_dir: Path) -> dict[str, dict]:
    """Return class/struct compounds keyed by Doxygen name."""
    out = {}
    for path in list(xml_dir.glob("class*.xml")) + list(xml_dir.glob("struct*.xml")):
        root = ET.parse(path).getroot()
        compound = root.find("compounddef")
        if compound is None:
            continue
        name = compound.findtext("compoundname")
        source = _location_path(compound.find("location"))
        if not name or source is None:
            continue
        out[name] = {"kind": compound.get("kind", "class"), "file": source}
    return out


def _function_directive(member: ET.Element) -> str | None:
    """Breathe ``doxygenfunction`` argument: name plus Doxygen argsstring.

    Bare names cannot disambiguate overloads, templates, or operators. Breathe
    matches the parameter list against Doxygen XML (issue #289).
    """
    name = member.findtext("name")
    if not name or "::" in name or name.startswith("__"):
        return None
    if not (IDENT.match(name) or name.startswith("operator")):
        return None
    args = (member.findtext("argsstring") or "").strip()
    return f"{name}{args}" if args else name


def file_members(xml_dir: Path) -> tuple[dict[str, Path], dict[str, Path], dict[str, Path]]:
    """Return file-level enums, typedefs and functions.

    Functions are keyed by the full Breathe directive argument (name +
    parameter list) so overloads each get their own ``doxygenfunction``.
    """
    enums, typedefs, functions = {}, {}, {}
    for path in xml_dir.glob("*_8h.xml"):
        root = ET.parse(path).getroot()
        compound = root.find("compounddef")
        if compound is None or compound.get("kind") != "file":
            continue
        source = _location_path(compound.find("location"))
        if source is None:
            continue
        for section in compound.findall("sectiondef"):
            for member in section.findall("memberdef"):
                kind = member.get("kind")
                name = member.findtext("name")
                if not name or "::" in name or name.startswith("__"):
                    continue
                if kind == "enum":
                    if IDENT.match(name):
                        enums[name] = source
                elif kind == "typedef":
                    if IDENT.match(name):
                        typedefs[name] = source
                elif kind == "function":
                    directive = _function_directive(member)
                    if directive:
                        functions[directive] = source
    return enums, typedefs, functions


def belongs_to(path: Path, lib: dict) -> bool:
    if not any(is_under(path, base) for base in lib["inputs_abs"]):
        return False
    return not is_excluded(path, lib)


def library_classes(lib: dict, all_compounds: dict) -> dict[str, dict]:
    out = {}
    for name, info in all_compounds.items():
        if "::" in name:
            continue
        if belongs_to(info["file"], lib):
            out[name] = info
    return out


def render_body(
    classes: dict[str, dict],
    enum_files: dict[str, Path],
    typedef_files: dict[str, Path],
    function_files: dict[str, Path],
    headers: list[Path],
) -> list[str]:
    lines = [".. contents:: Header files", "    :depth: 1", "    :local:", ""]

    by_file: dict[Path, list[str]] = {}
    for name, info in classes.items():
        by_file.setdefault(info["file"].resolve(), []).append(name)
    enums_by_file: dict[Path, list[str]] = {}
    for name, source in enum_files.items():
        enums_by_file.setdefault(source.resolve(), []).append(name)
    typedefs_by_file: dict[Path, list[str]] = {}
    for name, source in typedef_files.items():
        typedefs_by_file.setdefault(source.resolve(), []).append(name)
    functions_by_file: dict[Path, list[str]] = {}
    for name, source in function_files.items():
        functions_by_file.setdefault(source.resolve(), []).append(name)

    for header in headers:
        resolved_header = header.resolve()
        header_classes = sorted(by_file.pop(resolved_header, []))
        header_enums = sorted(enums_by_file.get(resolved_header, []))
        header_typedefs = sorted(typedefs_by_file.get(resolved_header, []))
        header_functions = sorted(functions_by_file.get(resolved_header, []))
        if not (header_classes or header_enums or header_typedefs or header_functions):
            continue
        section = header.name
        lines += [section, "=" * len(section), ""]
        for name in header_classes:
            info = classes[name]
            directive = "doxygenclass" if info["kind"] == "class" else "doxygenstruct"
            lines += [f".. {directive}:: {name}", "   :members:", ""]
        for name in header_enums:
            lines += [f".. doxygenenum:: {name}", ""]
        for name in header_typedefs:
            lines += [f".. doxygentypedef:: {name}", ""]
        for name in header_functions:
            lines += [f".. doxygenfunction:: {name}", ""]

    return lines


def render_page(
    lib: dict,
    classes: dict[str, dict],
    enum_files: dict[str, Path],
    typedef_files: dict[str, Path],
    function_files: dict[str, Path],
    headers: list[Path],
    srcdir: Path = EN_DIR,
) -> str:
    title = lib["title"]
    entry_doc = resolve_entry_doc(
        lib["name"], srcdir=srcdir, explicit_doc=lib.get("doc"), config_path=lib["config_path"]
    )
    lines = [
        "#" * len(title),
        title,
        "#" * len(title),
        "",
        f"This is the per-class, per-method reference for {lib['display']}. The "
        "signatures and descriptions are rendered from the Doxygen comments in the "
        "headers through esp-docs and Breathe.",
        "",
    ]
    if entry_doc:
        lines += [
            f"See :doc:`/{entry_doc}` for concepts, setup, examples and behavior.",
            "",
        ]
    lines += render_body(classes, enum_files, typedef_files, function_files, headers)
    return "\n".join(lines).rstrip() + "\n"


def generate_doxyfile() -> None:
    write_doxyfile(discover_libraries())
    print(f"wrote {DOXYFILE.relative_to(REPO)}")


def _prune_stale_pages(expected: set[str]) -> None:
    if not API_DIR.is_dir():
        return
    for path in API_DIR.glob("*.rst"):
        if path.name in expected:
            continue
        path.unlink()


def write_page_stubs(libraries: list[dict], srcdir: Path = EN_DIR) -> None:
    """Create the API pages early so Sphinx can resolve toctree references."""
    if not libraries:
        _prune_stale_pages(set())
        return
    API_DIR.mkdir(parents=True, exist_ok=True)
    expected = set()
    for lib in libraries:
        output = f"{lib['name']}.rst"
        expected.add(output)
        target = API_DIR / output
        target.write_text(render_page(lib, {}, {}, {}, {}, [], srcdir=srcdir))
    _prune_stale_pages(expected)


def _unlink_stale_library_includes() -> None:
    for pattern in ("api.inc", "api.rst"):
        for path in LIBRARIES_DIR.rglob(pattern):
            path.unlink()


def generate_pages(app) -> None:
    libraries = discover_libraries()
    srcdir = Path(app.srcdir)
    if not libraries:
        _prune_stale_pages(set())
        _unlink_stale_library_includes()
        return

    xml_dir = Path(app.config.build_dir) / "xml_in"
    if not (xml_dir / "index.xml").is_file():
        raise RuntimeError(f"missing Doxygen XML at {xml_dir}; run_doxygen did not generate it")

    normalize_doxygen_typedef_xml(xml_dir)

    all_compounds = compounds(xml_dir)
    all_enums, all_typedefs, all_functions = file_members(xml_dir)

    API_DIR.mkdir(parents=True, exist_ok=True)
    expected = set()
    written = []
    for lib in libraries:
        classes = library_classes(lib, all_compounds)
        enums = {name: source for name, source in all_enums.items() if belongs_to(source, lib)}
        typedefs = {
            name: source for name, source in all_typedefs.items() if belongs_to(source, lib) and name not in classes
        }
        functions = {name: source for name, source in all_functions.items() if belongs_to(source, lib)}
        headers = library_headers(lib)
        output = f"{lib['name']}.rst"
        expected.add(output)
        target = API_DIR / output
        target.write_text(render_page(lib, classes, enums, typedefs, functions, headers, srcdir=srcdir))
        written.append(target)

    _prune_stale_pages(expected)
    _unlink_stale_library_includes()
    for path in written:
        print(f"wrote {path.relative_to(REPO)}")


def _is_adorn_line(line: str) -> bool:
    stripped = line.rstrip()
    return len(stripped) >= 2 and len(set(stripped)) == 1 and stripped[0] in RST_ADORN


def _find_first_h2_line(lines: list[str]) -> int | None:
    """Return the line index where the first H2 section starts, or None."""
    h1_style: tuple[str, str] | None = None
    i = 0
    total = len(lines)
    while i < total:
        line = lines[i]
        if (
            _is_adorn_line(line)
            and i + 2 < total
            and lines[i + 1].strip()
            and not lines[i + 1][0].isspace()
            and _is_adorn_line(lines[i + 2])
            and lines[i + 2].rstrip()[0] == line.rstrip()[0]
            and len(line.rstrip()) >= len(lines[i + 1].rstrip())
            and len(lines[i + 2].rstrip()) >= len(lines[i + 1].rstrip())
        ):
            style = ("over", line.rstrip()[0])
            if h1_style is None:
                h1_style = style
            elif style != h1_style:
                return i
            i += 3
            continue

        if (
            line.strip()
            and not line[0].isspace()
            and not line.startswith("..")
            and i + 1 < total
            and _is_adorn_line(lines[i + 1])
            and len(lines[i + 1].rstrip()) >= len(line.rstrip())
        ):
            style = ("under", lines[i + 1].rstrip()[0])
            if h1_style is None:
                h1_style = style
            elif style != h1_style:
                return i
            i += 2
            continue

        i += 1
    return None


def _text_has_api_in_toctree(text: str, name: str) -> bool:
    target = f"api_reference/{name}"
    lines = text.splitlines()
    i = 0
    while i < len(lines):
        if lines[i].lstrip().startswith(".. toctree::"):
            indent = len(lines[i]) - len(lines[i].lstrip())
            i += 1
            while i < len(lines):
                cur = lines[i]
                if not cur.strip():
                    i += 1
                    continue
                cur_indent = len(cur) - len(cur.lstrip())
                if cur_indent <= indent:
                    break
                stripped = cur.strip()
                if not stripped.startswith(":") and target in stripped:
                    return True
                i += 1
            continue
        i += 1
    return False


def _library_has_api_toctree(srcdir: Path, entry_doc: str, name: str, current_text: str) -> bool:
    if _text_has_api_in_toctree(current_text, name):
        return True
    entry_path = srcdir / f"{entry_doc}.rst"
    if entry_path.parent != srcdir / "libraries":
        for sibling in entry_path.parent.rglob("*.rst"):
            if sibling == entry_path:
                continue
            if _text_has_api_in_toctree(sibling.read_text(), name):
                return True
    return False


def _inject_hidden_api_toctree(text: str, name: str) -> str:
    block = [
        ".. toctree::",
        "    :hidden:",
        "    :maxdepth: 1",
        "",
        f"    API Reference </api_reference/{name}>",
        "",
    ]
    lines = text.splitlines()
    insert_at = _find_first_h2_line(lines)
    if insert_at is None:
        return text.rstrip() + "\n\n" + "\n".join(block) + "\n"
    new_lines = lines[:insert_at] + block + lines[insert_at:]
    return "\n".join(new_lines) + "\n"


def _rewrite_disabled_api_refs(text: str, disabled: dict[str, dict]) -> str:
    for name, info in disabled.items():
        pattern = DISABLED_API_DOC_RE_CACHE.get(name)
        if pattern is None:
            escaped = re.escape(name)
            pattern = re.compile(rf":doc:`(?:([^`<]+?)\s*<)?/api_reference/{escaped}>?`")
            DISABLED_API_DOC_RE_CACHE[name] = pattern
        fallback = f"the {info['display']} header files"
        text = pattern.sub(lambda m: (m.group(1).strip() if m.group(1) else fallback), text)
    return text


def _source_read(app, docname, source) -> None:
    """Populate freeform library index and nest per-library API references."""
    srcdir = Path(app.srcdir)
    enabled_libs, disabled = discover_configs()

    if disabled and "/api_reference/" in source[0]:
        source[0] = _rewrite_disabled_api_refs(source[0], disabled)

    if docname == "libraries/index" and LIBRARIES_TOCTREE_DIRECTIVE in source[0]:
        entries = discover_libraries_index_entries(srcdir, enabled_libs)
        toctree_lines = [".. toctree::", "    :maxdepth: 1", ""]
        toctree_lines += [f"    {entry}" for entry in entries]
        source[0] = source[0].replace(LIBRARIES_TOCTREE_DIRECTIVE, "\n".join(toctree_lines))
        return

    for lib in enabled_libs:
        entry_doc = resolve_entry_doc(
            lib["name"], srcdir=srcdir, explicit_doc=lib.get("doc"), config_path=lib["config_path"]
        )
        if docname != entry_doc:
            continue
        name = lib["name"]
        if not (srcdir / "api_reference" / f"{name}.rst").is_file():
            return
        if not _library_has_api_toctree(srcdir, entry_doc, name, source[0]):
            source[0] = _inject_hidden_api_toctree(source[0], name)
        if f"/api_reference/{name}" not in source[0].replace(f"API Reference </api_reference/{name}>", ""):
            source[0] = (
                source[0].rstrip()
                + "\n\n.. rubric:: API Reference\n\n"
                + f"The per-class, per-method reference is in :doc:`/api_reference/{name}`.\n"
            )
        return


def _doctree_read(app, doctree) -> None:
    """Move auto-injected API Reference toctrees to the end of the library menu.

    In RST text, anything placed after the last H2 heading becomes a child of
    that H2 section rather than a sibling under H1. Moving the wrapper node to
    the end of the H1 section before ``TocTreeCollector.process_doc`` (priority
    500) makes ``API Reference`` the final sidebar entry under the library.
    """
    from docutils import nodes
    from sphinx import addnodes

    h1_section = next((c for c in doctree.children if isinstance(c, nodes.section)), None)
    if h1_section is None:
        return

    srcdir = Path(app.srcdir)
    docname = app.env.docname
    for lib in discover_libraries():
        entry_doc = resolve_entry_doc(
            lib["name"], srcdir=srcdir, explicit_doc=lib.get("doc"), config_path=lib["config_path"]
        )
        if docname != entry_doc:
            continue
        expected_entries = [("API Reference", f"api_reference/{lib['name']}")]
        to_move = []
        for child in h1_section.children:
            if not isinstance(child, nodes.compound) or "toctree-wrapper" not in child.get("classes", []):
                continue
            sub_tocs = list(child.findall(addnodes.toctree))
            if len(sub_tocs) == 1 and sub_tocs[0].get("entries") == expected_entries:
                to_move.append(child)
        for child in to_move:
            h1_section.remove(child)
            h1_section.append(child)
        return


def _config_inited(app, config) -> None:
    libraries = discover_libraries()
    write_doxyfile(libraries)
    write_page_stubs(libraries, srcdir=Path(app.srcdir))
    print(f"wrote {DOXYFILE.relative_to(REPO)}")


def setup(app):
    # Doxyfile must exist before dummy_build_system emits 'defines-generated',
    # which triggers run_doxygen.
    app.connect("config-inited", _config_inited)
    # run_doxygen has produced xml_in by builder-inited.
    app.connect("builder-inited", generate_pages)
    app.connect("source-read", _source_read)
    # Run before TocTreeCollector.process_doc (priority 500).
    app.connect("doctree-read", _doctree_read, priority=400)
    return {"parallel_read_safe": False, "parallel_write_safe": False}


if __name__ == "__main__":
    generate_doxyfile()
