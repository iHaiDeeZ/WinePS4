/* Host test with simulated kernel failures. From the repository root in WSL:
 * clang -O1 -ffunction-sections -fdata-sections -Wl,--gc-sections -fsanitize=address,undefined tests/vm-release.c -o /tmp/wineps4-vm-test && /tmp/wineps4-vm-test */
#include "../port/ps4_wine_vm.c"
#include <assert.h>

static int calls, fail_at, deny_read;
int32_t sceKernelMunmap(void *addr, size_t size)
{
    assert(size && size <= 4 * GIB);
    return ++calls == fail_at ? -1 : 0;
}
int32_t sceKernelReleaseDirectMemory(off_t start, size_t len)
{
    abort(); /* Two freed pages: nothing goes back yet. */
}
int32_t sceKernelMprotect(const void *addr, size_t size, int32_t prot)
{
    return deny_read;
}
int32_t sceKernelMapNamedSystemFlexibleMemory(void **addr, size_t len, int32_t prot, int32_t flags, const char *name)
{
    abort(); /* A failed unmap must stop the conversion. */
}

int main(void)
{
    static char page[HOST_PAGE] __attribute__((aligned(HOST_PAGE)));
    uintptr_t a = GIB, b = a + 4 * GIB, c = (uintptr_t)page;
    assert(valid_range((void *)(ADDR_LIMIT - 1), 1));
    assert(!valid_range((void *)(ADDR_LIMIT - 1), 2));
    assert(!valid_range(page, SIZE_MAX));

    assert(page_set(a, PAGE_DIRECT + 7) && page_set(b, PAGE_DIRECT + 8));
    backed_direct = 2;
    fail_at = 2;
    assert(release_range(a, b + HOST_PAGE) == -1);
    assert(page_get(a) == PAGE_UNTRACKED && page_get(b) == PAGE_DIRECT + 8);
    assert(backed_direct == 1 && free_count == 1 && free_pages[0] == 7);
    assert(!release_range(b, b + HOST_PAGE));
    assert(!backed_direct && free_count == 2 && free_pages[1] == 8);

    assert(page_set(c, PAGE_DIRECT + 9));
    backed_direct = 1;
    deny_read = 1;
    assert(!move_to_flexible(c, c + HOST_PAGE, PROT_EXEC));
    assert(calls == 3 && errno == EACCES);
    deny_read = 0;
    fail_at = 4;
    assert(!move_to_flexible(c, c + HOST_PAGE, PROT_EXEC));
    assert(calls == 4 && page_get(c) == PAGE_DIRECT + 9);
    assert(backed_direct == 1 && free_count == 2);
}
