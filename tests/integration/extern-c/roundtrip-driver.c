// Copyright (c) 2026 Zode.Z. All rights reserved.
// Licensed under the Apache License, Version 2.0 (the "License").

#include <stdint.h>
#include <stdio.h>

extern int32_t entry(int32_t*, const int32_t*) __asm__(ENTRY_SYMBOL);

static int32_t trace[5];
static unsigned count;
static int32_t* expected;
static const int32_t* input;
static int invalid;

static void observe(const int32_t* address) {
  if (count >= 5 || address != (count == 1 ? input : expected)) {
    invalid = 1;
    return;
  }
  trace[count++] = *address;
}

int32_t inspect(const int32_t* value) {
  observe(value);
  return *value;
}

int32_t* advance(int32_t* destination, int32_t delta) {
  observe(destination);
  *destination += delta;
  return destination;
}

const uint32_t* echo(const uint32_t* value) {
  observe((const int32_t*)value);
  return value;
}

void record(const int32_t* value) { observe(value); }

static int run(int32_t start, int32_t delta) {
  int32_t destination = start;
  const int32_t source = delta;
  expected = &destination;
  input = &source;
  count = 0;
  const int32_t result = entry(&destination, &source);
  printf("return=%d memory=%d source=%d trace=%d,%d,%d,%d,%d\n", result, destination, source,
         trace[0], trace[1], trace[2], trace[3], trace[4]);
  return invalid || count != 5 || result != start + start + delta || destination != start + delta ||
         source != delta || trace[0] != start || trace[1] != delta || trace[2] != start ||
         trace[3] != destination || trace[4] != destination;
}

int main(void) { return run(17, 8) || run(-12, 4); }
