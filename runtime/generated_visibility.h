#pragma once

// Forced into generated C when everything links into one executable. GCC reaches
// variables of other translation units through the GOT even with -fPIE unless
// their declarations are hidden.
#pragma GCC visibility push(hidden)
