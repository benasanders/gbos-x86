/*
 * patch_hwc3_brightness.c
 *
 * Patches Android 17 android.hardware.composer.hwc3-service.drm in-memory so
 * HwcDisplay::SetBrightness() applies a perceptual gamma-2.0 laptop brightness
 * curve when persistent HDR (vendor.hwc.drm.persistent_hdr=true) is active,
 * instead of feeding Android's 2000-nit phone HLG linear output directly into
 * PQ PLANE_CSC while simultaneously double-dimming the panel's AUX backlight.
 *
 * Dynamically resolves all ELF targets (HwcDisplay::SetBrightness callsite,
 * ScaleBrightnessRangeToMinBrightness, convertLinearToGamma, PLT entries for
 * property_get_bool / property_get / strtof, "vendor.hwc.drm.persistent_hdr",
 * and R-E LOAD segment zero-padding). Exits non-zero without writing output if
 * any target is missing or ambiguous.
 */
#include <elf.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/*
 * Unique bytes in HwcDisplay::SetBrightness(float):
 *   +0x00: 84 c0                      test   %al, %al
 *   +0x02: 74 32                      je     +0x32
 *   +0x04: e8 <rel32>                 call   ScaleBrightnessRangeToMinBrightness
 *   +0x09: c5 f9 7e 83 c8 02 00 00    vmovd  %xmm0, 0x2c8(%rbx)
 *   +0x11: 48 8b bb 88 03 00 00       mov    0x388(%rbx), %rdi
 *   +0x18: 48 85 ff                   test   %rdi, %rdi
 *   +0x1b: 74 3f                      je     +0x3f
 *   +0x1d: c5 f9 7e c0                vmovd  %xmm0, %eax
 */
static const uint8_t kSetBrtHead[] = {0x84, 0xc0, 0x74, 0x32, 0xe8};
static const uint8_t kSetBrtTail[] = {
    0xc5, 0xf9, 0x7e, 0x83, 0xc8, 0x02, 0x00, 0x00,
    0x48, 0x8b, 0xbb, 0x88, 0x03, 0x00, 0x00,
    0x48, 0x85, 0xff,
    0x74, 0x3f,
    0xc5, 0xf9, 0x7e, 0xc0
};

/*
 * Unique prefix of convertLinearToGamma(double) in hwc3-service.drm:
 *   c5 fb 59 0d xx xx xx xx   vmulsd rip_12_0(%rip), %xmm0, %xmm1
 *   c5 f9 57 c0               vxorpd %xmm0, %xmm0, %xmm0
 *   c5 f9 2e c1               vucomisd %xmm1, %xmm0
 *   77 30                     ja +0x30
 *   c5 fb 10 05 xx xx xx xx   vmovsd rip_1_0(%rip), %xmm0
 *   c5 f9 2e c1               vucomisd %xmm1, %xmm0
 *   73 23                     jae +0x23
 */
static ssize_t find_linear_to_gamma(const uint8_t *buf, size_t start, size_t end) {
    ssize_t found = -1;
    for (size_t i = start; i + 32 <= end; i++) {
        if (buf[i] == 0xc5 && buf[i + 1] == 0xfb && buf[i + 2] == 0x59 && buf[i + 3] == 0x0d &&
            memcmp(buf + i + 8, "\xc5\xf9\x57\xc0\xc5\xf9\x2e\xc1\x77\x30\xc5\xfb\x10\x05", 14) == 0 &&
            memcmp(buf + i + 26, "\xc5\xf9\x2e\xc1\x73\x23", 6) == 0) {
            if (found != -1) return -2;
            found = (ssize_t)i;
        }
    }
    return found;
}

static ssize_t find_set_brightness(const uint8_t *buf, size_t start, size_t end) {
    ssize_t found = -1;
    size_t total = 5 + 4 + sizeof(kSetBrtTail);
    for (size_t i = start; i + total <= end; i++) {
        if (memcmp(buf + i, kSetBrtHead, sizeof(kSetBrtHead)) == 0 &&
            memcmp(buf + i + 9, kSetBrtTail, sizeof(kSetBrtTail)) == 0) {
            if (found != -1) return -2;
            found = (ssize_t)i;
        }
    }
    return found;
}

static ssize_t find_bytes_unique(const uint8_t *buf, size_t len, const void *pat, size_t plen) {
    ssize_t found = -1;
    if (len < plen) return -1;
    for (size_t i = 0; i <= len - plen; i++) {
        if (memcmp(buf + i, pat, plen) == 0) {
            if (found != -1) return -2;
            found = (ssize_t)i;
        }
    }
    return found;
}

static int64_t vma_to_off(const Elf64_Ehdr *eh, const uint8_t *buf, uint64_t vma) {
    const Elf64_Phdr *ph = (const Elf64_Phdr *)(buf + eh->e_phoff);
    for (uint16_t i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type == PT_LOAD && vma >= ph[i].p_vaddr && vma < ph[i].p_vaddr + ph[i].p_filesz) {
            return (int64_t)(ph[i].p_offset + (vma - ph[i].p_vaddr));
        }
    }
    return -1;
}

static int64_t off_to_vma(const Elf64_Ehdr *eh, const uint8_t *buf, uint64_t off) {
    const Elf64_Phdr *ph = (const Elf64_Phdr *)(buf + eh->e_phoff);
    for (uint16_t i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type == PT_LOAD && off >= ph[i].p_offset && off < ph[i].p_offset + ph[i].p_filesz) {
            return (int64_t)(ph[i].p_vaddr + (off - ph[i].p_offset));
        }
    }
    return -1;
}

static uint64_t find_plt_symbol(const Elf64_Ehdr *eh, const uint8_t *buf, size_t len, const char *name) {
    if (eh->e_shoff == 0 || eh->e_shoff + (size_t)eh->e_shnum * sizeof(Elf64_Shdr) > len) return 0;
    const Elf64_Shdr *sh = (const Elf64_Shdr *)(buf + eh->e_shoff);
    const Elf64_Shdr *shstr_s = &sh[eh->e_shstrndx];
    const char *shstr = (const char *)(buf + shstr_s->sh_offset);

    const Elf64_Shdr *rela_plt = NULL, *plt = NULL, *dynsym = NULL, *dynstr = NULL;
    for (uint16_t i = 0; i < eh->e_shnum; i++) {
        const char *sname = shstr + sh[i].sh_name;
        if (strcmp(sname, ".rela.plt") == 0) rela_plt = &sh[i];
        else if (strcmp(sname, ".plt") == 0) plt = &sh[i];
        else if (strcmp(sname, ".dynsym") == 0) dynsym = &sh[i];
        else if (strcmp(sname, ".dynstr") == 0) dynstr = &sh[i];
    }
    if (!rela_plt || !plt || !dynsym || !dynstr) return 0;

    const Elf64_Rela *rels = (const Elf64_Rela *)(buf + rela_plt->sh_offset);
    size_t nrels = rela_plt->sh_size / sizeof(Elf64_Rela);
    const Elf64_Sym *syms = (const Elf64_Sym *)(buf + dynsym->sh_offset);
    const char *strs = (const char *)(buf + dynstr->sh_offset);

    /* Standard x86-64 PLT: header is 16 bytes, each entry is 16 bytes starting at plt->sh_addr + 16 */
    for (size_t idx = 0; idx < nrels; idx++) {
        uint32_t sym_idx = ELF64_R_SYM(rels[idx].r_info);
        if ((size_t)sym_idx * sizeof(Elf64_Sym) >= dynsym->sh_size) continue;
        const char *sym_name = strs + syms[sym_idx].st_name;
        if (strcmp(sym_name, name) == 0) {
            return plt->sh_addr + 16 + idx * 16;
        }
    }
    return 0;
}

/*
 * Trampoline template (234 bytes). Relocation slots (int32 little-endian):
 *   +12 (next=+16): call ScaleBrightnessRangeToMinBrightness
 *   +24 (next=+28): lea  "vendor.hwc.drm.persistent_hdr"(%rip), %rdi
 *   +31 (next=+35): call property_get_bool@plt
 *   +62 (next=+66): call property_get@plt
 *   +73 (next=+77): call strtof@plt
 *   +120 (next=+124): call convertLinearToGamma
 */
static const uint8_t kTrampTemplate[234] = {
    0x55, 0x48, 0x89, 0xe5, 0x48, 0x81, 0xec, 0x80, 0x00, 0x00, 0x00, 0xe8, 0x00, 0x00, 0x00, 0x00,
    0xc5, 0xfa, 0x11, 0x45, 0xfc, 0x48, 0x8d, 0x3d, 0x00, 0x00, 0x00, 0x00, 0x31, 0xf6, 0xe8, 0x00,
    0x00, 0x00, 0x00, 0x84, 0xc0, 0x0f, 0x84, 0x86, 0x00, 0x00, 0x00, 0x48, 0x8d, 0x3d, 0x9a, 0x00,
    0x00, 0x00, 0x48, 0x8d, 0x75, 0x90, 0x48, 0x8d, 0x15, 0xa5, 0x00, 0x00, 0x00, 0xe8, 0x00, 0x00,
    0x00, 0x00, 0x48, 0x8d, 0x7d, 0x90, 0x31, 0xf6, 0xe8, 0x00, 0x00, 0x00, 0x00, 0xc5, 0xf8, 0x2e,
    0x05, 0x6b, 0x00, 0x00, 0x00, 0x76, 0x5a, 0xc5, 0xfa, 0x5d, 0x05, 0x5d, 0x00, 0x00, 0x00, 0xc5,
    0xfa, 0x11, 0x45, 0xf8, 0xc5, 0xfa, 0x10, 0x4d, 0xfc, 0xc5, 0xf8, 0x2e, 0xc8, 0x73, 0x34, 0xc5,
    0xf2, 0x5e, 0xc0, 0xc5, 0xfa, 0x5a, 0xc0, 0xe8, 0x00, 0x00, 0x00, 0x00, 0xc5, 0xfb, 0x5a, 0xc0,
    0xc5, 0xfa, 0x59, 0xc0, 0xc5, 0xfa, 0x59, 0x05, 0x38, 0x00, 0x00, 0x00, 0xc5, 0xfa, 0x58, 0x05,
    0x34, 0x00, 0x00, 0x00, 0xc5, 0xfa, 0x59, 0x45, 0xf8, 0xc5, 0xfa, 0x10, 0x15, 0x1b, 0x00, 0x00,
    0x00, 0xc9, 0xc3, 0xc5, 0xf8, 0x28, 0xc1, 0xc5, 0xfa, 0x10, 0x15, 0x0d, 0x00, 0x00, 0x00, 0xc9,
    0xc3, 0xc5, 0xfa, 0x10, 0x45, 0xfc, 0xc5, 0xf8, 0x28, 0xd0, 0xc9, 0xc3, 0x00, 0x00, 0x80, 0x3f,
    0xcd, 0xcc, 0x4c, 0x3d, 0x29, 0x5c, 0x7f, 0x3f, 0x0a, 0xd7, 0x23, 0x3b, 0x76, 0x65, 0x6e, 0x64,
    0x6f, 0x72, 0x2e, 0x68, 0x77, 0x63, 0x2e, 0x64, 0x72, 0x6d, 0x2e, 0x68, 0x64, 0x72, 0x5f, 0x74,
    0x70, 0x00, 0x30, 0x2e, 0x37, 0x35, 0x34, 0x35, 0x38, 0x00
};

static void put_rel32(uint8_t *dst, uint64_t next_vma, uint64_t target_vma) {
    int32_t rel = (int32_t)((int64_t)target_vma - (int64_t)next_vma);
    memcpy(dst, &rel, 4);
}

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: %s <in_hwc3-service.drm> <out_hwc3-service.drm>\n", argv[0]);
        return 2;
    }
    int fd = open(argv[1], O_RDONLY);
    if (fd < 0) { perror("open input"); return 1; }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < (off_t)sizeof(Elf64_Ehdr) || st.st_size > (32 * 1024 * 1024)) {
        close(fd);
        fprintf(stderr, "invalid input size\n");
        return 1;
    }
    size_t len = (size_t)st.st_size;
    uint8_t *buf = (uint8_t *)malloc(len);
    if (!buf) { close(fd); return 1; }
    size_t off = 0;
    while (off < len) {
        ssize_t r = read(fd, buf + off, len - off);
        if (r <= 0) { free(buf); close(fd); return 1; }
        off += (size_t)r;
    }
    close(fd);

    Elf64_Ehdr *eh = (Elf64_Ehdr *)buf;
    if (memcmp(eh->e_ident, ELFMAG, SELFMAG) != 0 || eh->e_ident[EI_CLASS] != ELFCLASS64 || eh->e_machine != EM_X86_64) {
        fprintf(stderr, "not an x86_64 ELF64 binary\n");
        free(buf);
        return 1;
    }

    /* Find R-E PT_LOAD segment */
    Elf64_Phdr *ph = (Elf64_Phdr *)(buf + eh->e_phoff);
    Elf64_Phdr *re_ph = NULL;
    uint64_t next_seg_off = len;
    for (uint16_t i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type == PT_LOAD && (ph[i].p_flags & (PF_R | PF_X)) == (PF_R | PF_X)) {
            re_ph = &ph[i];
        }
    }
    if (!re_ph) { fprintf(stderr, "no R-E PT_LOAD segment\n"); free(buf); return 1; }
    for (uint16_t i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type == PT_LOAD && ph[i].p_offset > re_ph->p_offset && ph[i].p_offset < next_seg_off) {
            next_seg_off = ph[i].p_offset;
        }
    }

    size_t rx_start = (size_t)re_ph->p_offset;
    size_t rx_end = rx_start + (size_t)re_ph->p_filesz;
    size_t tramp_off = (rx_end + 31) & ~(size_t)31;
    if (tramp_off + sizeof(kTrampTemplate) + 16 > next_seg_off || tramp_off + sizeof(kTrampTemplate) > len) {
        fprintf(stderr, "insufficient R-E padding (%zu..%zu)\n", tramp_off, (size_t)next_seg_off);
        free(buf);
        return 1;
    }
    for (size_t i = tramp_off; i < tramp_off + sizeof(kTrampTemplate); i++) {
        if (buf[i] != 0) {
            fprintf(stderr, "non-zero byte in R-E padding at 0x%zx\n", i);
            free(buf);
            return 1;
        }
    }

    ssize_t sb_off = find_set_brightness(buf, rx_start, rx_end);
    ssize_t ltg_off = find_linear_to_gamma(buf, rx_start, rx_end);
    static const char kPersistProp[] = "vendor.hwc.drm.persistent_hdr";
    ssize_t prop_off = find_bytes_unique(buf, len, kPersistProp, sizeof(kPersistProp));
    if (sb_off < 0 || ltg_off < 0 || prop_off < 0) {
        fprintf(stderr, "pattern lookup failed (sb=%zd ltg=%zd prop=%zd)\n", sb_off, ltg_off, prop_off);
        free(buf);
        return 1;
    }

    int64_t sb_vma = off_to_vma(eh, buf, (uint64_t)sb_off);
    int64_t ltg_vma = off_to_vma(eh, buf, (uint64_t)ltg_off);
    int64_t prop_vma = off_to_vma(eh, buf, (uint64_t)prop_off);
    if (sb_vma < 0 || ltg_vma < 0 || prop_vma < 0) {
        fprintf(stderr, "VMA translation failed\n");
        free(buf);
        return 1;
    }

    int32_t orig_scale_rel;
    memcpy(&orig_scale_rel, buf + sb_off + 5, 4);
    uint64_t call_vma = (uint64_t)sb_vma + 4;
    uint64_t scale_vma = call_vma + 5 + (int64_t)orig_scale_rel;
    if (vma_to_off(eh, buf, scale_vma) < 0) {
        fprintf(stderr, "invalid ScaleBrightness target 0x%llx\n", (unsigned long long)scale_vma);
        free(buf);
        return 1;
    }

    uint64_t plt_prop_bool = find_plt_symbol(eh, buf, len, "property_get_bool");
    uint64_t plt_prop_get = find_plt_symbol(eh, buf, len, "property_get");
    uint64_t plt_strtof = find_plt_symbol(eh, buf, len, "strtof");
    if (!plt_prop_bool || !plt_prop_get || !plt_strtof) {
        fprintf(stderr, "PLT symbol lookup failed (bool=0x%llx get=0x%llx strtof=0x%llx)\n",
                (unsigned long long)plt_prop_bool, (unsigned long long)plt_prop_get, (unsigned long long)plt_strtof);
        free(buf);
        return 1;
    }

    uint64_t tramp_vma = re_ph->p_vaddr + (tramp_off - rx_start);
    uint8_t tramp[sizeof(kTrampTemplate)];
    memcpy(tramp, kTrampTemplate, sizeof(tramp));
    put_rel32(tramp + 12, tramp_vma + 16, scale_vma);
    put_rel32(tramp + 24, tramp_vma + 28, (uint64_t)prop_vma);
    put_rel32(tramp + 31, tramp_vma + 35, plt_prop_bool);
    put_rel32(tramp + 62, tramp_vma + 66, plt_prop_get);
    put_rel32(tramp + 73, tramp_vma + 77, plt_strtof);
    put_rel32(tramp + 120, tramp_vma + 124, (uint64_t)ltg_vma);

    memcpy(buf + tramp_off, tramp, sizeof(tramp));
    put_rel32(buf + sb_off + 5, call_vma + 5, tramp_vma);
    /* Change vmovd %xmm0, %eax (c5 f9 7e c0) -> vmovd %xmm2, %eax (c5 f9 7e d0) */
    buf[(size_t)sb_off + 5 + 4 + sizeof(kSetBrtTail) - 1] = 0xd0;

    uint64_t new_filesz = ((tramp_off + sizeof(tramp) - rx_start) + 15) & ~(uint64_t)15;
    re_ph->p_filesz = new_filesz;
    re_ph->p_memsz = new_filesz;

    int out = open(argv[2], O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (out < 0) { perror("open output"); free(buf); return 1; }
    off = 0;
    while (off < len) {
        ssize_t w = write(out, buf + off, len - off);
        if (w <= 0) { close(out); unlink(argv[2]); free(buf); return 1; }
        off += (size_t)w;
    }
    fchmod(out, 0755);
    close(out);
    free(buf);
    return 0;
}
