#!/usr/bin/env python3
"""Validate local Doxygen HTML links, anchors, and assets; supports repository subpaths."""
from html.parser import HTMLParser
from pathlib import Path
from urllib.parse import unquote, urlsplit
import sys
class Links(HTMLParser):
    def __init__(self): super().__init__(); self.refs=[]; self.anchors=set()
    def handle_starttag(self, tag, attrs):
        values=dict(attrs)
        if values.get("id"): self.anchors.add(values["id"])
        if values.get("name"): self.anchors.add(values["name"])
        for key in ("href","src","poster","data"):
            if values.get(key): self.refs.append(values[key])
def main(root):
    root=Path(root).resolve(); pages=list(root.rglob("*.html")); parsers={}; errors=[]
    for page in pages:
        parser=Links()
        try: parser.feed(page.read_text(encoding="utf-8")); parsers[page]=parser
        except Exception as exc: errors.append(f"{page}: {exc}")
    for page, parser in parsers.items():
        for ref in parser.refs:
            url=urlsplit(ref)
            if url.scheme or url.netloc or (not url.path and not url.fragment): continue
            target=(page.parent/unquote(url.path)).resolve() if url.path else page
            if not target.is_relative_to(root): errors.append(f"{page.relative_to(root)}: target escapes HTML root: {ref}"); continue
            if not target.is_file(): errors.append(f"{page.relative_to(root)}: missing local target: {ref}"); continue
            if url.fragment and target in parsers and unquote(url.fragment) not in parsers[target].anchors:
                errors.append(f"{page.relative_to(root)}: missing anchor: {ref}")
    if errors: print("\n".join(errors)); return 1
    print(f"Core Doxygen links/assets/anchors: PASS ({len(pages)} pages; relative references support subpath hosting)"); return 0
if __name__=="__main__":
    if len(sys.argv)!=2: raise SystemExit("usage: validate_docs.py HTML_ROOT")
    raise SystemExit(main(sys.argv[1]))
