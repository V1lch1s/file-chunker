#pragma once

#ifndef CHUNKER_H
#define CHUNKER_H

#include <stddef.h>

int split_file(const char *input_file, const char *output_dir, size_t max_bytes);

#endif
