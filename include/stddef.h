#ifndef _STDDEF_H
#define _STDDEF_H

#ifndef NULL
#define NULL ((void*)0)
#endif

typedef __SIZE_TYPE__ size_t;
typedef __PTRDIFF_TYPE__ ptrdiff_t;

#define offsetof(type, member) ((size_t)&((type*)0)->member)

typedef __INTPTR_TYPE__ intptr_t;

#endif
