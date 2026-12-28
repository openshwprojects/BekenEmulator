#include "esp/esp_symbols.h"

#include <algorithm>

namespace {
u32 le32(const Bytes &b, size_t at) {
    return (u32)(u8)b[at] | ((u32)(u8)b[at + 1] << 8) | ((u32)(u8)b[at + 2] << 16) | ((u32)(u8)b[at + 3] << 24);
}
u16 le16(const Bytes &b, size_t at) { return (u16)((u8)b[at] | ((u8)b[at + 1] << 8)); }
bool fail(std::string *error, const char *text) { if (error) *error = text; return false; }

struct RawSymbol {
    std::string name;
    u32 value, size;
    unsigned type; /* STT_* */
    bool global;
};

/* Every named OBJECT and FUNC symbol of every .symtab, in file order. */
bool read_raw_symbols(const Bytes &elf, std::vector<RawSymbol> &out, std::string *error)
{
    if (elf.size() < 52 || elf.compare(0, 4, "\x7f" "ELF") != 0)
        return fail(error, "not an ELF file");
    if (elf[4] != 1 || elf[5] != 1)
        return fail(error, "only 32-bit little-endian ELF files are supported");
    const u32 shoff = le32(elf, 0x20);
    const unsigned shentsize = le16(elf, 0x2e), shnum = le16(elf, 0x30);
    if (shentsize < 40 || !shnum || (u64)shoff + (u64)shentsize * shnum > elf.size())
        return fail(error, "ELF section header table is outside the file");
    bool found = false;
    for (unsigned i = 0; i < shnum; ++i) {
        const size_t sh = shoff + (size_t)i * shentsize;
        if (le32(elf, sh + 4) != 2) continue; /* SHT_SYMTAB */
        const u32 offset = le32(elf, sh + 0x10), size = le32(elf, sh + 0x14);
        const u32 link = le32(elf, sh + 0x18), entsize = le32(elf, sh + 0x24);
        if (link >= shnum || entsize < 16 || (u64)offset + size > elf.size())
            return fail(error, "ELF symbol table is malformed");
        const size_t strsh = shoff + (size_t)link * shentsize;
        const u32 stroff = le32(elf, strsh + 0x10), strsize = le32(elf, strsh + 0x14);
        if ((u64)stroff + strsize > elf.size())
            return fail(error, "ELF string table is outside the file");
        /* The entry size is the file's to claim, up to 4 GB: the walk is counted in 64 bits,
         * so that a step past the table ends it instead of wrapping round to the file's start. */
        const u64 table_end = (u64)offset + size;
        for (u64 entry = offset; entry + 16 <= table_end; entry += entsize) {
            const size_t at = (size_t)entry;
            const u32 name = le32(elf, at);
            const u8 info = (u8)elf[at + 12];
            const unsigned type = info & 15, bind = info >> 4;
            if ((type != 1 && type != 2) || !name || name >= strsize) continue; /* OBJECT, FUNC */
            const char *text = elf.data() + stroff + name;
            const size_t max = strsize - name;
            size_t length = 0;
            while (length < max && text[length]) ++length;
            if (length == max) continue;
            RawSymbol s;
            s.name.assign(text, length);
            s.value = le32(elf, at + 4);
            s.size = le32(elf, at + 8);
            s.type = type;
            s.global = bind == 1 || bind == 2;
            out.push_back(s);
        }
        found = true;
    }
    return found ? true : fail(error, "ELF file has no symbol table");
}
}

bool read_elf_symbols(const Bytes &elf, std::map<std::string, u32> &symbols, std::string *error)
{
    std::vector<RawSymbol> raw;
    if (!read_raw_symbols(elf, raw, error)) return false;
    std::map<std::string, bool> global;
    for (size_t i = 0; i < raw.size(); ++i) {
        std::map<std::string, bool>::iterator g = global.find(raw[i].name);
        if (g != global.end() && g->second && !raw[i].global) continue;
        symbols[raw[i].name] = raw[i].value;
        global[raw[i].name] = raw[i].global;
    }
    return true;
}

bool read_elf_functions(const Bytes &elf, std::vector<ElfFunction> &functions, std::string *error)
{
    std::vector<RawSymbol> raw;
    functions.clear();
    if (!read_raw_symbols(elf, raw, error)) return false;
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i].type != 2) continue; /* FUNC */
        ElfFunction f;
        f.address = raw[i].value;
        f.size = raw[i].size;
        f.name = raw[i].name;
        functions.push_back(f);
    }
    std::sort(functions.begin(), functions.end());
    return true;
}

std::string function_at(const std::vector<ElfFunction> &sorted, u32 address)
{
    ElfFunction key;
    key.address = address;
    key.size = 0;
    key.name = std::string(1, (char)0x7f); /* after every name at this address */
    std::vector<ElfFunction>::const_iterator f = std::upper_bound(sorted.begin(), sorted.end(), key);
    if (f == sorted.begin()) return std::string();
    --f;
    if (f->size && address - f->address >= f->size) return std::string();
    return f->name;
}
