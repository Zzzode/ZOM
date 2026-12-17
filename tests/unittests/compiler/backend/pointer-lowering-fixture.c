// Copyright (c) 2026 Zode.Z. All rights reserved
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

// Phase F4 host interop fixture. The ZOM object exports zom_f4_* pointer
// routines; this C driver links against it and exercises safe references, raw
// and double pointers, a self-referential linked list, unsigned pointer
// comparisons, alias-safe rebuilding, zero-sized reference addresses, and
// overwrite/destructor ordering at O0 and O2.

#include <stdint.h>

struct Pair {
  int32_t x;
  int32_t y;
};

struct Node {
  int32_t value;
  struct Node* next;
};

extern int32_t zom_f4_ref_get(const int32_t* r);
extern void zom_f4_ref_set(int32_t* r, int32_t value);
extern const int32_t* zom_f4_ref_identity(const int32_t* r);

extern int32_t zom_f4_raw_get(const int32_t* p);
extern void zom_f4_raw_set(int32_t* p, int32_t value);

extern int32_t zom_f4_dbl_get(int32_t* const* pp);
extern void zom_f4_dbl_set(int32_t* const* pp, int32_t value);

extern int32_t zom_f4_list_sum(const struct Node* head);
extern void zom_f4_list_double(struct Node* head);

extern int32_t zom_f4_is_null(const int32_t* p);
extern int32_t zom_f4_ptr_gt_null(const int32_t* p);

extern void zom_f4_swap_pair(struct Pair* r);
extern const char* zom_f4_zst_addr(void);
extern void zom_f4_overwrite_order(int32_t* dst, int32_t new_value);

// Recorder invoked by the ZOM overwrite sequence's destructor call.
static int32_t g_dropped_value = -1;
void zom_f4_record_drop(int32_t* p) { g_dropped_value = *p; }

int main(void) {
  int32_t value = 42;

  // Safe-reference read/write/identity with nonnull/align/dereferenceable.
  if (zom_f4_ref_get(&value) != 42) { return 1; }
  zom_f4_ref_set(&value, 43);
  if (value != 43) { return 2; }
  const int32_t* identity = zom_f4_ref_identity(&value);
  if (identity != &value || *identity != 43) { return 3; }

  // Raw pointer read/write.
  if (zom_f4_raw_get(&value) != 43) { return 4; }
  zom_f4_raw_set(&value, 44);
  if (value != 44) { return 5; }

  // Two-level pointer dereference.
  int32_t inner = 7;
  int32_t* first = &inner;
  int32_t** second = &first;
  if (zom_f4_dbl_get(second) != 7) { return 6; }
  zom_f4_dbl_set(second, 9);
  if (inner != 9) { return 7; }

  // Self-referential linked list traversal and rewrite.
  struct Node third = {30, 0};
  struct Node second_node = {20, &third};
  struct Node first_node = {10, &second_node};
  if (zom_f4_list_sum(&first_node) != 60) { return 8; }
  zom_f4_list_double(&first_node);
  if (first_node.value != 20 || second_node.value != 40 || third.value != 60) { return 9; }
  if (first_node.next != &second_node || second_node.next != &third) { return 10; }

  // Null judgment and unsigned ordering. A stack address has a high bit set
  // on 64-bit hosts, so signed comparison against zero would misclassify it;
  // the unsigned `p > null` predicate must still be true.
  if (zom_f4_is_null(0) != 1) { return 11; }
  if (zom_f4_is_null(&value) != 0) { return 12; }
  if (zom_f4_ptr_gt_null(0) != 0) { return 13; }
  if (zom_f4_ptr_gt_null(&value) != 1) { return 14; }

  // Alias-safe self-reference rebuild.
  struct Pair pair = {1, 2};
  zom_f4_swap_pair(&pair);
  if (pair.x != 2 || pair.y != 1) { return 15; }

  // A zero-sized reference still names a valid non-null address.
  if (zom_f4_zst_addr() == 0) { return 16; }

  // Overwrite sequence must observe the old value in the destructor before the
  // new value is written.
  int32_t holder = 7;
  g_dropped_value = -1;
  zom_f4_overwrite_order(&holder, 9);
  if (g_dropped_value != 7) { return 17; }
  if (holder != 9) { return 18; }

  return 0;
}
