/* runtime_windows_utf8.h - a program's manifest on Windows: every file name, argument, environment
 * variable and other text that the system's 8-bit calls take or give is UTF-8, as on other systems
 * (without it "Kesä.txt" is written to the disk under another name), and a path may be longer than
 * 260 characters where the PC allows it.
 *
 * A manifest is a resource, which the linker takes from the .rsrc sections of any object file:
 * three folders (its type 24, its id 1, its language) and the text. Included once, by the C
 * runtime, which the compiler is built with too. */
#if defined(_WIN32) && defined(__x86_64__)
__asm__(
    ".section .rsrc$01,\"dr\"\n"
    ".p2align 2\n"
    "rae_manifest_root:\n"
    " .long 0, 0\n .short 0, 0, 0, 1\n"
    " .long 24, 0x80000018\n"
    " .long 0, 0\n .short 0, 0, 0, 1\n"
    " .long 1, 0x80000030\n"
    " .long 0, 0\n .short 0, 0, 0, 1\n"
    " .long 1033, 0x48\n"
    " .rva rae_manifest_text\n"
    " .long rae_manifest_end - rae_manifest_text, 65001, 0\n"
    ".section .rsrc$02,\"dr\"\n"
    ".p2align 3\n"
    "rae_manifest_text:\n"
    " .ascii \"<assembly xmlns='urn:schemas-microsoft-com:asm.v1' manifestVersion='1.0'>\"\n"
    " .ascii \"<compatibility xmlns='urn:schemas-microsoft-com:compatibility.v1'><application>\"\n"
    " .ascii \"<supportedOS Id='{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}'/></application></compatibility>\"\n"
    " .ascii \"<application xmlns='urn:schemas-microsoft-com:asm.v3'><windowsSettings>\"\n"
    " .ascii \"<activeCodePage xmlns='http://schemas.microsoft.com/SMI/2019/WindowsSettings'>UTF-8</activeCodePage>\"\n"
    " .ascii \"<longPathAware xmlns='http://schemas.microsoft.com/SMI/2016/WindowsSettings'>true</longPathAware>\"\n"
    " .ascii \"</windowsSettings></application></assembly>\"\n"
    "rae_manifest_end:\n"
    " .p2align 3\n"
    ".text\n");
#endif
