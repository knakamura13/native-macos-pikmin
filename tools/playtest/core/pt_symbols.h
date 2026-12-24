// Finds things in the running game that dlsym cannot see. Header only, for plugins.
//
//   pt_symbol("__ZN...")          any symbol of the executable, exported or local
//   pt_static_this(caller, callee) address of the file-static pointer whose object `caller` passes as
//                                  `this` to `callee`. Optimised builds merge file statics into nameless
//                                  blocks, so the machine code is the only record of where they are.
//
// Both return null when nothing is found. Look every result up once and check it.
#ifndef PLAYTEST_SYMBOLS_H
#define PLAYTEST_SYMBOLS_H

#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <stdint.h>
#include <string.h>

static inline void* pt_symbol(const char* mangled)
{
	if (void* exported = dlsym(RTLD_MAIN_ONLY, mangled[0] == '_' ? mangled + 1 : mangled)) return exported;
	for (uint32_t i = 0; i < _dyld_image_count(); i++) {
		const mach_header_64* header = (const mach_header_64*)_dyld_get_image_header(i);
		if (header->filetype != MH_EXECUTE) continue;
		const intptr_t slide               = _dyld_get_image_vmaddr_slide(i);
		const segment_command_64* linkedit = nullptr;
		const symtab_command* table        = nullptr;
		const char* p                      = (const char*)(header + 1);
		for (uint32_t c = 0; c < header->ncmds; c++) {
			const load_command* command = (const load_command*)p;
			if (command->cmd == LC_SEGMENT_64 && strcmp(((const segment_command_64*)p)->segname, SEG_LINKEDIT) == 0) linkedit = (const segment_command_64*)p;
			if (command->cmd == LC_SYMTAB) table = (const symtab_command*)p;
			p += command->cmdsize;
		}
		if (!linkedit || !table) return nullptr;
		const char* base      = (const char*)(linkedit->vmaddr + slide - linkedit->fileoff);
		const nlist_64* entry = (const nlist_64*)(base + table->symoff);
		const char* names     = base + table->stroff;
		for (uint32_t s = 0; s < table->nsyms; s++) {
			if ((entry[s].n_type & N_STAB) || (entry[s].n_type & N_TYPE) != N_SECT) continue;
			if (strcmp(names + entry[s].n_un.n_strx, mangled) == 0) return (void*)(entry[s].n_value + slide);
		}
	}
	return nullptr;
}

static inline void** pt_static_this(const char* caller, const char* callee, int occurrence = 0, int limit = 4000)
{
#if defined(__aarch64__)
	const uint32_t* code   = (const uint32_t*)pt_symbol(caller);
	const uintptr_t target = (uintptr_t)pt_symbol(callee);
	if (!code || !target) return nullptr;
	for (int i = 0; i < limit; i++) {
		if ((code[i] & 0xFC000000u) != 0x94000000u) continue; // bl
		const int64_t offset = (int64_t)((int32_t)(code[i] << 6) >> 6) * 4;
		if ((uintptr_t)(code + i) + offset != target || occurrence-- > 0) continue;
		// Backwards: what was loaded into x0?
		uint32_t reg = 0;
		for (int j = i - 1; j >= 0 && j > i - 24; j--) {
			const uint32_t op = code[j];
			if ((op & 0xFC000000u) == 0x94000000u) return nullptr;                                                     // another call wrote x0
			if ((op & 0xFFE0FFE0u) == 0xAA0003E0u && (op & 31) == reg) { reg = op >> 16 & 31; continue; }              // mov reg, other
			if ((op & 0xFFC00000u) != 0xF9400000u || (op & 31) != reg) continue;                                       // ldr reg, [base, #imm]
			const uint32_t baseReg = op >> 5 & 31;
			uintptr_t address      = (op >> 10 & 0xFFF) * 8;
			for (int k = j - 1; k >= 0; k--) {
				const uint32_t def = code[k];
				if ((def & 0xFF800000u) == 0x91000000u && (def & 31) == baseReg && (def >> 5 & 31) == baseReg) { // add base, base, #imm
					address += (def >> 10 & 0xFFF) << ((def >> 22 & 1) * 12);
				} else if ((def & 0x9F000000u) == 0x90000000u && (def & 31) == baseReg) {                         // adrp base, page
					const int64_t page = (int64_t)((int32_t)((def >> 5 & 0x7FFFF) << 13) >> 11) | (def >> 29 & 3);
					return (void**)(((uintptr_t)(code + k) & ~(uintptr_t)0xFFF) + page * 4096 + address);
				}
			}
			return nullptr;
		}
		return nullptr;
	}
#else
	(void)caller; (void)callee; (void)occurrence; (void)limit;
#endif
	return nullptr;
}

#endif // PLAYTEST_SYMBOLS_H
