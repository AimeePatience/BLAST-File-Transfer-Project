#!/usr/bin/env python3
"""md2html.py - render FINAL_REPORT.md to a styled HTML file for
headless-browser PDF printing. Usage: python md2html.py"""
import markdown
from pathlib import Path

root = Path(__file__).parent
src = (root / "FINAL_REPORT.md").read_text(encoding="utf-8")

body = markdown.markdown(
    src,
    extensions=["tables", "fenced_code", "sane_lists"],
)

html = f"""<!DOCTYPE html>
<html><head><meta charset="utf-8">
<title>BLAST over UDP - Final Project Report</title>
<style>
  @page {{ margin: 1.8cm; }}
  body {{ font-family: 'Times New Roman', Times, serif;
         font-size: 12pt; line-height: 1.35; color: #1a1a1a;
         max-width: 46em; margin: 0 auto; padding: 0.5em; }}
  h1 {{ font-size: 16pt; border-bottom: 2px solid #333; padding-bottom: .25em; }}
  h2 {{ font-size: 13pt; margin-top: 1.1em; border-bottom: 1px solid #ccc;
       padding-bottom: .15em; }}
  h3 {{ font-size: 12pt; margin-top: 1em; }}
  p, li {{ margin: 0.35em 0; }}
  table {{ border-collapse: collapse; margin: 0.7em 0; font-size: 10pt; }}
  th, td {{ border: 1px solid #999; padding: 2px 7px; text-align: left; }}
  th {{ background: #eee; }}
  code {{ font-family: Consolas, 'Courier New', monospace; font-size: 10pt;
         background: #f4f4f4; padding: 1px 4px; border-radius: 3px; }}
  pre {{ background: #f6f8fa; border: 1px solid #ddd; border-radius: 4px;
        padding: 7px 10px; overflow-x: auto; font-size: 8.5pt;
        line-height: 1.25; }}
  pre code {{ background: none; padding: 0; }}
  img {{ max-width: 100%; }}
  hr {{ border: none; border-top: 1px solid #ccc; margin: 1.4em 0; }}
  blockquote {{ border-left: 3px solid #ccc; margin-left: 0;
               padding-left: 1em; color: #444; }}
</style></head><body>
{body}
</body></html>"""

out = root / "FINAL_REPORT.html"
out.write_text(html, encoding="utf-8")
print(out)
