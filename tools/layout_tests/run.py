#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Host test for tos_book book_layout: word wrapping and Liang soft hyphens.

Compiles the production book_layout.c with the CC + tools/render/stubs pattern
(same as tools/font_tests/run.py) and a fixed glyph-width model.
"""
import pathlib
import subprocess

ROOT = pathlib.Path(__file__).resolve().parents[2]
OUT = ROOT / "build" / "layout-tests"
OUT.mkdir(parents=True, exist_ok=True)

cmd = ["cc", "-std=gnu11", "-O1", "-w"]
for p in [
    "tools/render/stubs",
    "drivers/epdiy/src",
    "drivers/epdiy/include",
    "components/tos_book/include",
    "components/tos_book",
    "components/tos_font/include",
    "components/tos_i18n/include",
    "components/tos_mem/include",
]:
    cmd += ["-I" + str(ROOT / p)]

binary = OUT / "book_layout_test"
subprocess.run(cmd + [str(ROOT / "tools/layout_tests/test_book_layout.c"), "-o", str(binary)], check=True)
subprocess.run([str(binary)], check=True)
