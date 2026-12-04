#!/usr/bin/env python3
"""Repair Doxygen 1.18 alphabetical quick-index anchors in generated function pages."""
from html.parser import HTMLParser
from pathlib import Path
import re, sys
class FirstLetterItems(HTMLParser):
    def __init__(self): super().__init__(); self.found=set(); self.in_li=False; self.parts=[]
    def handle_starttag(self, tag, attrs):
        if tag.lower()=="li": self.in_li=True; self.parts=[]
        elif self.in_li: self.parts.append(" ")
    def handle_data(self, data):
        if self.in_li: self.parts.append(data)
    def handle_endtag(self, tag):
        if tag.lower()=="li" and self.in_li:
            text="".join(self.parts).strip()
            if text and text[0].isalpha(): self.found.add(text[0].lower())
            self.in_li=False

def main(root):
    root=Path(root)
    for page in root.glob("functions*.html"):
        source=page.read_text(encoding="utf-8")
        parser=FirstLetterItems(); parser.feed(source)
        wanted=set(re.findall(r'href="#index_([a-z])"',source))
        for letter in wanted:
            if letter not in parser.found: raise SystemExit(f"No alphabetical list entry {letter!r} in {page}")
            if f'id="index_{letter}"' in source or f'name="index_{letter}"' in source: continue
            pattern=re.compile(r'<li(?=[\s>])')
            placed=[False]
            def add_anchor(match):
                if placed[0]: return match.group(0)
                rest=source[match.end():]
                # Match the list text by stripping inline markup at the start.
                plain=re.sub(r'<[^>]+>', '', rest[:256]).lstrip()
                if plain and plain[0].lower()==letter:
                    placed[0]=True
                    return f'<li id="index_{letter}"'
                return match.group(0)
            source,count=pattern.subn(add_anchor,source,count=0)
            # Confirm exactly one generated id; the parser guard above ensures matching member exists.
            if not placed[0] and f'id="index_{letter}"' not in source: raise SystemExit(f"Could not place alphabetical anchor {letter!r} in {page}")
        page.write_text(source,encoding="utf-8",newline="\n")
    print("Doxygen alphabetical index anchors: normalized")
if __name__=="__main__":
    if len(sys.argv)!=2: raise SystemExit("usage: fix_doxygen_index_anchors.py HTML_ROOT")
    main(sys.argv[1])
