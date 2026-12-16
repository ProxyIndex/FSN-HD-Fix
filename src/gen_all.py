#!/usr/bin/env python3
"""Generate .def (plain exports), MASM stubs (tail-jmp trampolines) and fills.inc for the proxy.

Usage: python src/gen_all.py [build_dir] [exports_json]
"""
import json, os, sys

HOOKED = {
    "glTexImage2D", "glTexSubImage2D", "glTexParameteri", "glViewport",
    "glBindFramebuffer", "glGenFramebuffers", "glDeleteFramebuffers", "glDeleteTextures",
    "glFramebufferTexture2D", "glBlitFramebuffer", "glBindTexture",
    "glGetString", "glFlush", "wglGetProcAddress", "wglCreateContext", "wglMakeCurrent",
    "glDrawArrays", "glDrawElements",
    "glEnable",
    "glDisable",
    "glEnableClientState",
    "glDisableClientState",
    "glTexEnvi",
    "glTexEnvf",
    "glTexEnviv",
    "glTexEnvfv",
    "glVertexPointer",
    "glTexCoordPointer",
    "glColorPointer",
    "glMatrixMode",
    "glLoadIdentity",
    "glLoadMatrixf",
    "glOrtho",
    "glClear",
    "glClearColor",
    "glScissor",
    "glBlendFunc",
    "glDrawBuffer",
    "glReadBuffer",
    "glBegin",
    "glEnd",
    "glVertex2f",
    "glVertex3f",
    "glTexCoord2f",
    "glColor4f",
    "glPushMatrix",
    "glPopMatrix",
    "glTranslatef",
    "glScalef",
}

HERE = os.path.dirname(os.path.abspath(__file__))
OUTDIR = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.join(os.path.dirname(HERE), "build")
EXPORTS = os.path.abspath(sys.argv[2]) if len(sys.argv) > 2 else os.path.join(HERE, "exports.json")


def main():
    with open(EXPORTS, "r", encoding="utf-8") as f:
        exps = json.load(f)
    names = [n for _o, n in exps if n]
    fwd = [n for n in names if n not in HOOKED]
    os.makedirs(OUTDIR, exist_ok=True)

    # .def: plain export list with ordinals
    lines = ["LIBRARY opengl32", "EXPORTS"]
    for ordinal, name in exps:
        if name:
            lines.append(f"    {name} @{ordinal}")
    with open(os.path.join(OUTDIR, "opengl32_proxy.def"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")

    # stubs.asm: data pointers + tail-jmp stubs
    asm = ["OPTION CASEMAP:NONE", ".data"]
    for n in fwd:
        asm.append(f"PUBLIC p_{n}")
        asm.append(f"p_{n} QWORD 0")
    asm.append(".code")
    for n in fwd:
        asm.append(f"PUBLIC {n}")
        asm.append(f"{n} PROC")
        asm.append(f"    jmp QWORD PTR [p_{n}]")
        asm.append(f"{n} ENDP")
    asm.append("END")
    with open(os.path.join(OUTDIR, "stubs.asm"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(asm) + "\n")

    # fills.inc: extern decls + assignments (included in DllMain)
    inc = []
    for n in fwd:
        inc.append(f'extern "C" void* p_{n};')
    inc.append("static void fillRealPointers() {")
    for n in fwd:
        inc.append(f'    p_{n} = (void*)GetProcAddress(g_real, "{n}");')
    inc.append("}")
    with open(os.path.join(OUTDIR, "fills.inc"), "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(inc) + "\n")
    print(f"def+asm+fills generated: {len(fwd)} stubs, {len(HOOKED)} hooked -> {OUTDIR}")


if __name__ == "__main__":
    main()
