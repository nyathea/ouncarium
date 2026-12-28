/* SPDX-License-Identifier: GPL-2.0-or-later */
/* libounce's malloc (mimalloc), built once more: this one takes the place of the library's.
 *
 * As it comes, it puts blocks of 84 to 512 KiB into pages of 4 MiB, one for each size and
 * thread. That is fast with much memory. Here Linux has most of it, and once no 4 MiB are
 * left in one piece, 100 KiB cannot be had any more, while 1 MiB can. Without those pages
 * each block above 64 KiB has memory of its own. */
#define MI_ENABLE_LARGE_PAGES 0
#include "source/switch2/malloc/malloc.c"

#include <stdio.h>

/* What is free, for the log: a section of 32 MiB is only for blocks of one kind until all
 * of it is free again, so much can be free and still be of no use. */
void ouncarium_describe_heap(char *text, size_t size)
{
	static const struct {
		mi_chunkbin_t bin;
		const char *name;
	} kinds[] = {
		{MI_CBIN_NONE, "unused"},
		{MI_CBIN_OTHER, "large"},
		{MI_CBIN_MEDIUM, "medium"},
		{MI_CBIN_SMALL, "small"},
		{MI_CBIN_HUGE, "ends of huge blocks"},
	};
	size_t sections[MI_CBIN_COUNT] = {0}, slices[MI_CBIN_COUNT] = {0}, longest[MI_CBIN_COUNT] = {0};
	mi_subproc_t *const subproc = _mi_subproc_main();
	const size_t arenas = mi_arenas_get_count(subproc);
	for (size_t index = 0; index < arenas; ++index) {
		mi_arena_t *const arena = mi_arena_from_index(subproc, index);
		if (arena == NULL)
			continue;
		mi_bbitmap_t *const map = arena->slices_free;
		const size_t chunks = mi_bbitmap_chunk_count(map);
		for (size_t chunk = 0; chunk < chunks; ++chunk) {
			size_t count = 0, run = 0, best = 0;
			for (size_t bit = 0; bit < MI_BCHUNK_BITS; ++bit) {
				const mi_bfield_t field =
					mi_atomic_load_relaxed(&map->chunks[chunk].bfields[bit / MI_BFIELD_BITS]);
				run = (field >> (bit % MI_BFIELD_BITS)) & 1 ? run + 1 : 0;
				count += run != 0;
				best = run > best ? run : best;
			}
			if (count == 0)
				continue;
			const mi_chunkbin_t bin = mi_bbitmap_debug_get_bin(&map->chunkmap_bins[0], chunk);
			++sections[bin];
			slices[bin] += count;
			longest[bin] = best > longest[bin] ? best : longest[bin];
		}
	}
	int length = snprintf(text, size, "heap: %zu MiB aside", (size_t)(_heapPagesGetFreeSize() >> 20));
	for (size_t kind = 0; kind < sizeof(kinds) / sizeof(kinds[0]); ++kind) {
		if (length < 0 || (size_t)length >= size)
			return;
		const mi_chunkbin_t bin = kinds[kind].bin;
		length += snprintf(text + length, size - (size_t)length,
			"; %s: %zu MiB in %zu sections, %zu KiB in one piece", kinds[kind].name,
			slices[bin] * MI_ARENA_SLICE_SIZE >> 20, sections[bin],
			longest[bin] * MI_ARENA_SLICE_SIZE >> 10);
	}
}
