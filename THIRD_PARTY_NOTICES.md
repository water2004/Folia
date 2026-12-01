# Third-party notices

Folia includes and uses third-party software. The complete, version-specific
license notices distributed with the application are generated at:

`src/app-winui/Assets/licenses/THIRD-PARTY-NOTICES.txt`

The generated bundle is authoritative. It includes the repository's Boost.UT
test fork, the SRELL search engine, MathJax and its fonts, Tree-sitter and its
language grammars, ICU4C charset detection and conversion, the usvg normalizer
dependency graph, and Windows App SDK/NuGet packages. Native Mermaid notices
are in `src/mermaid/THIRD_PARTY_NOTICES.md`. Dependencies that are present
only because the Windows App SDK package graph restores them are listed too;
their presence does not imply that Folia embeds a WebView editor.

Regenerate the file after changing native, NuGet, or Cargo dependencies:

```powershell
powershell -ExecutionPolicy Bypass -File .\tools\generate-third-party-notices.ps1
```

Folia itself is licensed under the MIT License in `LICENSE`.

## PDF writing

- PDFio 1.6.0 uses the Apache License 2.0. Its source and notices are in third_party/pdfio.
- zlib 1.4 uses the zlib License. Its source and license are in third_party/zlib.

## AI protocols

- nlohmann/json 3.12.0: MIT. Source, license and hash are in
  `third_party/nlohmann-json`.
