#ifndef BK_ESP_SYMBOLS_H
#define BK_ESP_SYMBOLS_H

#include "common.h"

/* Function and object symbols (name -> address) from the .symtab of an
 * ELF32 little-endian executable, such as the firmware ELF a build produces
 * next to its flash image. Local and global symbols are both kept; for a
 * duplicated name the global one wins. */
bool read_elf_symbols(const Bytes &elf, std::map<std::string, u32> &symbols, std::string *error = 0);

struct ElfFunction {
    u32 address;
    u32 size; /* 0 when the ELF does not say: the function runs up to the next one */
    std::string name;
    bool operator<(const ElfFunction &o) const {
        return address < o.address || (address == o.address && name < o.name);
    }
};

/* The FUNC symbols of the same .symtab, local and global, sorted by address. */
bool read_elf_functions(const Bytes &elf, std::vector<ElfFunction> &functions, std::string *error = 0);

/* The name of the function holding `address` in a sorted list: the last one
 * starting at or below it, when the address lies within its size. Empty when
 * no function holds it. */
std::string function_at(const std::vector<ElfFunction> &sorted, u32 address);

#endif
