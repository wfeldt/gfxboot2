#define _GNU_SOURCE
#define _FILE_OFFSET_BITS	64

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <getopt.h>
#include <stdint.h>
#include <ctype.h>

// initial vocabulary (note: "{" & "}" are special)
#define WITH_PRIM_NAMES 	1
#define WITH_TYPE_NAMES 	1
#include "vocabulary.h"

#define ENCODE_CODE_END		1

#define MAX_INCLUDE		16
// Don't overdo things - allow for max 1 GiB file size.
// If you change this, also adjust the error message in read_file().
#define MAX_FILE_SIZE		(1 << 30)

// Put (some arbitrary) limit to code block nesting to keep things sane.
#define MAX_INDENT		256

// when resizing in add_data(), do it in at least DATA_INCREMENT steps
#define DATA_INCREMENT		(1 << 16)

// when resizing in new_code(), do it in at least CODE_LIST_INCREMENT steps
#define CODE_LIST_INCREMENT	(1 << 4)

// when resizing in new_dict(), do it in at least DICT_LIST_INCREMENT steps
#define DICT_LIST_INCREMENT	(1 << 4)

// run at most this many optimization passes
#define MAX_OPTIMIZATION_PASSES	100

// run at most this many encoding passes
#define MAX_ENCODING_PASSES	100

// ptr, line: used by parser
typedef struct {
  unsigned real_size;		// allocated size
  unsigned size;		// actually used sise (<= real_size)
  uint8_t *data;		// allocated memory
  uint8_t *ptr;			// pointer into data; will be updated when realloc-ed
  char *name;			// name of file data was read from
  int line;			// line counter
} file_data_t;

struct option options[] = {
  { "create", 1, NULL, 'c' },
  { "output", 1, NULL, 'o' },
  { "show", 0, NULL, 's' },
  { "log", 1, NULL, 'l' },
  { "opt", 0, NULL, 'O' },
  { "lib", 1, NULL, 'L' },
  { "include", 1, NULL, 'I' },
  { "no-end", 0, NULL, 'x' },
  { "help", 0, NULL, 'h' },
  { }
};

typedef struct {
  char *name;
  type_t type;
  int line;
  int del, ref, ref_idx, ref_ind, def, def_idx, def_ind, ref0, ref0_idx;
  struct {
    unsigned char *p;
    unsigned u;
    unsigned p_len;
  } value;
} dict_t;

typedef struct {
  char *name;
  type_t type;
  unsigned idx;
  unsigned ofs;
  unsigned size;
  unsigned xref_to;
  unsigned jmp_to;
  unsigned indent;
  unsigned skip:1;
  unsigned no_ofs:1;
  int line, incl_level;
  struct {
    unsigned char *p;
    uint64_t u;
    unsigned p_len;
  } value;
  unsigned char *enc;
} code_t;

typedef struct {
  unsigned real_size;		// allocated entries
  unsigned size;		// used entries
  dict_t *entries;		// dict entry array
} dict_list_t;

typedef struct {
  unsigned real_size;		// allocated entries
  unsigned size;		// used entries
  code_t *entries;		// code entry array
} code_list_t;

void help(void);
int read_file(const char *name, file_data_t *fd);
int write_file(const char *name, file_data_t *fd);
void add_data(file_data_t *fd, const void *buffer, unsigned size);
unsigned file_type(file_data_t *fd);
uint64_t decode_number(const uint8_t *data, unsigned len);
void encode_number(uint8_t *data, uint64_t val, unsigned len);
code_t *new_code(code_list_t *code_list);
code_t *clone_code(code_list_t *code_list, unsigned code_idx);
dict_t *new_dict(dict_list_t *dict_list);
uint32_t read_uint32_le(file_data_t *fd, unsigned ofs);
uint64_t read_uint64_le(file_data_t *fd, unsigned ofs);
int get_hex(char *s, unsigned len, unsigned *val);
char *utf8_encode(unsigned uc);
int utf8_decode(char **s);
char *utf8_quote(unsigned uc);
char *next_word(char **ptr, int *len, int *line);
int parse_include_comment(char *comment, file_data_t *fd);
int find_in_dict(dict_list_t *dict_list, char *name);
int translate(code_list_t *code_list, unsigned pass);
int compile(file_data_t *fd, code_list_t *code_list, dict_list_t *dict_list, FILE *log_file);
int init_code_list(code_list_t *code_list);
int init_dict_list(dict_list_t *dict_list);
int free_dict_list(dict_list_t *dict_list);
int optimize(code_list_t *code_list, dict_list_t *dict_list, FILE *log_file);
int check_vocabulary(dict_list_t *dict_list, FILE *log_file);
int encode_code(code_list_t *code_list, FILE *log_file);
int write_code(file_data_t *fd, code_list_t *code_list, FILE *log_file);
int parse_source(code_list_t *code_list, dict_list_t *dict_list, file_data_t *fd);
void optimize_dict(code_list_t *code_list, dict_list_t *dict_list, FILE *log_file);
unsigned next_code(code_list_t *code_list, unsigned pos);
code_t *find_code_by_ofs(code_list_t *code_list, unsigned ofs);
int optimize_code(code_list_t *code_list, dict_list_t *dict_list, FILE *log_file);
int optimize_code1(code_list_t *code_list, dict_list_t *dict_list, FILE *log_file);
int optimize_code2(code_list_t *code_list, dict_list_t *dict_list, FILE *log_file);
int optimize_code3(code_list_t *code_list, dict_list_t *dict_list, FILE *log_file);
int optimize_code4(dict_list_t *dict_list, FILE *log_file);
int optimize_code5(code_list_t *code_list, dict_list_t *dict_list, FILE *log_file);
int optimize_code6(code_list_t *code_list, FILE *log_file);
int log_code(code_list_t *code_list, FILE *log_file, int style);
unsigned decode_instr(uint8_t *data, type_t *type, int64_t *arg1, uint8_t **arg2);
int parse_binary(code_list_t *code_list, dict_list_t *dict_list, file_data_t *fd);
void inc_indentation(unsigned *indent);
void dec_indentation(unsigned *indent, code_t *code);

struct {
  unsigned verbose;
  unsigned optimize;
  unsigned show:1;
  unsigned encode_code_end:1;
  char *output_file;
  char *log_file_name;
  char *lib_path[16];
  unsigned lib_path_len;
} opt = { .encode_code_end = ENCODE_CODE_END };


int main(int argc, char **argv)
{
  int i;

  opterr = 0;

  while((i = getopt_long(argc, argv, "c:sfhI:L:l:O:o:vx", options, NULL)) != -1) {
    switch(i) {
      case 'c':
      case 'o':
        opt.output_file = optarg;
        break;

      case 's':
        opt.show = 1;
        break;

      case 'l':
        opt.log_file_name = optarg;
        break;

      case 'I':
      case 'L':
        if(opt.lib_path_len < sizeof opt.lib_path / sizeof *opt.lib_path) {
          opt.lib_path[opt.lib_path_len++] = optarg;
        }
        break;

      case 'O':
        opt.optimize = strtoul(optarg, NULL, 0);
        break;

      case 'x':
        opt.encode_code_end = 0;
        break;

      case 'v':
        opt.verbose++;
        break;

      default:
        help();
        return 0;
    }
  }

  argc -= optind; argv += optind;

  if(!argc) {
    help();
    return 1;
  }

  // implicitly activate logging (to stdout if no log file is specified) if verbose is set
  if(
    opt.verbose &&
    !opt.log_file_name &&
    (!opt.output_file || strcmp(opt.output_file, "-"))
  ) {
    opt.log_file_name = "-";
  }

  FILE *log_file = NULL;

  if(opt.log_file_name && *opt.log_file_name) {
    // dup stdout so it can be closed later
    log_file = strcmp(opt.log_file_name, "-") ? fopen(opt.log_file_name, "w") : fdopen(dup(fileno(stdout)), "a");
  }

  if(!opt.output_file && !log_file) log_file = fdopen(dup(fileno(stdout)), "a");

  file_data_t fd_out = {};
  code_list_t code_list = {};
  dict_list_t dict_list = {};

  int err = 0;

  file_data_t fd_src = {};

  err = init_code_list(&code_list);
  if(!err) err = init_dict_list(&dict_list);

  while(!err && argc--) {
    err = read_file(*argv++, &fd_src);
    if(err) break;
    if(file_type(&fd_src) == 1) {
      err = parse_binary(&code_list, &dict_list, &fd_src);
    }
    else {
      err = parse_source(&code_list, &dict_list, &fd_src);
    }
  }

  if(!err && opt.output_file) {
    err = compile(&fd_out, &code_list, &dict_list, log_file);
    if(!err) err = write_file(opt.output_file, &fd_out);
  }


  if(!err) err = log_code(&code_list, log_file, opt.output_file ? 1 : 0);

  if(log_file) {
    fflush(log_file);
    fclose(log_file);
  }

  return err;
}


void help()
{
  fprintf(stderr, "%s",
    "Usage: gfxboot-compile [OPTIONS] SOURCE(s)\n"
    "Compile/decompile gfxboot2 script to byte code.\n"
    "Options:\n"
    "  -o, --output FILE       Compile SOURCE(s) to FILE.\n"
    "  -c, --create FILE       Alias for --output.\n"
    "  -l, --log LOGFILE       Write compile log to LOGFILE.\n"
    "  -I, --include PATH      Add PATH to include/library file search path.\n"
    "  -L, --lib PATH          Alias for --include\n"
    "  -O, --opt LEVEL         Optimization level (0 - 3).\n"
    "  -v, --verbose           Increase log level (up to 3 times).\n"
    "  -h, --help              Show this help text.\n"
  );
}


// Read file.
//
// File size is limited to MAX_FILE_SIZE.
//
// Return data in file_data_t structure.
// Abort if any error occurs.
//
int read_file(const char *name, file_data_t *fd)
{
  if(!fd) return 1;

  *fd = (file_data_t) { };

  if(!name) return 1;

  FILE *f = strcmp(name, "-") ? fopen(name, "r") : stdin;

  if(!f) {
    // file not found; search in library path
    for(unsigned u = 0; u < opt.lib_path_len; u++) {
      char *s;
      asprintf(&s, "%s/%s", opt.lib_path[u], name);
      f = fopen(s, "r");
      if(f) {
        fd->name = s;
        break;
      }
      else {
        free(s);
      }
    }
  }
  else {
    fd->name = strdup(name);
  }
  
  if(!f) {
    perror(name);

    return 1;
  }

  if(fseek(f, 0, SEEK_END)) {
    perror(fd->name);

    return 1;
  }

  off_t file_size = ftello(f);

  if(file_size < 0 || file_size > MAX_FILE_SIZE) {
    fprintf(stderr, "%s: file exceeds maximum size of 1 GiB\n", fd->name);

    return 1;
  }

  fd->size = file_size;

  // 1 extra byte to avoid potential future realloc() when appending 1 byte
  fd->real_size = file_size + 1;

  if(fseek(f, 0, SEEK_SET)) {
    perror(fd->name);

    return 1;
  }

  fd->ptr = fd->data = calloc(1, fd->real_size);
  if(!fd->data) {
    fprintf(stderr, "read_file: malloc failed\n");

    return 1;
  }

  if(fread(fd->data, 1, fd->size, f) != fd->size) {
    perror(fd->name);

    return 1;
  }

  fclose(f);

  return 0;
}


// Write data to file.
//
// Return 0 if ok, 1 if something fails.
//
int write_file(const char *name, file_data_t *fd)
{
  if(!fd | !fd->data) return 1;

  FILE *f = strcmp(name, "-") ? fopen(name, "w") : stdout;

  if(!f) {
    perror(name);

    return 1;
  }

  if(fwrite(fd->data, fd->size, 1, f) != 1) {
    perror(name);

    return 1;
  }

  fclose(f);

  return 0;
}


// Add data from buffer to fd. Realloc if necessary.
//
// Aborts on error (out of memory).
//
void add_data(file_data_t *fd, const void *buffer, unsigned size)
{
  ssize_t ofs = 0;

  if(!size || !fd || !buffer) return;

  if(fd->ptr && fd->data) ofs = fd->ptr - fd->data;

  if(fd->size + size > fd->real_size) {
    fd->real_size = fd->size + size + DATA_INCREMENT;
    fd->data = realloc(fd->data, fd->real_size);
    if(!fd->data) fd->real_size = 0;
  }

  if(fd->size + size <= fd->real_size) {
    memcpy(fd->data + fd->size, buffer, size);
    fd->size += size;
  }
  else {
    fprintf(stderr, "Oops, out of memory? Aborted.\n");
    exit(10);
  }

  if(fd->ptr && fd->data) fd->ptr = fd->data + ofs;
}


// File type.
//
// 0: text file
// 1: compiled binary code
//
unsigned file_type(file_data_t *fd)
{
  return fd && fd->size > 8 && read_uint64_le(fd, 0) == GFXBOOT_MAGIC_64BIT ? 1 : 0;
}


// Decode unsigned 64-bit number.
//
// Numbers are encoded little-endian, 1 to 8 bytes.
//
uint64_t decode_number(const uint8_t *data, unsigned len)
{
  uint64_t val = 0;

  data += len;

  while(len--) {
    val <<= 8;
    val += *--data;
  }

  return val;
}


// Encode unsigned 64-bit number.
//
// Numbers are encoded little-endian, 1 to 8 bytes.
//
void encode_number(uint8_t *data, uint64_t val, unsigned len)
{
  while(len--) {
    *data++ = val;
    val >>= 8;
  }
}


// Create a new code entry in code entry list.
//
// Return pointer to new entry.
//
// Note: this may include a realloc() - invalidating any old pointers.
//
code_t *new_code(code_list_t *code_list)
{
  if(!code_list) {
    fprintf(stderr, "new_code: internal error\n");
    exit(10);
  }

  if(code_list->size >= code_list->real_size) {
    code_list->real_size += CODE_LIST_INCREMENT;
    code_list->entries = realloc(code_list->entries, code_list->real_size * sizeof *code_list->entries);
    memset(code_list->entries + code_list->size, 0, (code_list->real_size - code_list->size) * sizeof *code_list->entries);
  }

  code_list->entries[code_list->size].idx = code_list->size;

  return code_list->entries + code_list->size++;
}


// Clone an existing code entry in code entry list.
//
// Return pointer to new entry.
//
// Note: this may include a realloc() - invalidating any old pointers.
//
code_t *clone_code(code_list_t *code_list, unsigned code_idx)
{
  code_t *c = new_code(code_list);

  if(code_idx < code_list->size) {
    unsigned tmp_idx = c->idx;
    *c = code_list->entries[code_idx];
    c->idx = tmp_idx;

    if(c->enc && c->size > 0) {
      uint8_t *tmp_ptr = malloc(c->size);
      if(tmp_ptr) {
        memcpy(tmp_ptr, c->enc, c->size);
      }
      c->enc = tmp_ptr;
    }
  }

  return c;
}


// Create a new dictionary entry in dictionary entry list.
//
// Return pointer to new entry.
//
// Note: this may include a realloc() - invalidating any old pointers.
//
dict_t *new_dict(dict_list_t *dict_list)
{
  if(!dict_list) {
    fprintf(stderr, "new_dict: internal error\n");
    exit(10);
  }

  if(dict_list->size >= dict_list->real_size) {
    dict_list->real_size += DICT_LIST_INCREMENT;
    dict_list->entries = realloc(dict_list->entries, dict_list->real_size * sizeof *dict_list->entries);
    memset(dict_list->entries + dict_list->size, 0, (dict_list->real_size - dict_list->size) * sizeof *dict_list->entries);
  }

  return dict_list->entries + dict_list->size++;
}


uint32_t read_uint32_le(file_data_t *fd, unsigned ofs)
{
  uint32_t n = 0;

  if(ofs < fd->size + 4) {
    uint8_t *b = fd->data + ofs;
    n = ((unsigned) b[3] << 24) + (b[2] << 16) + (b[1] << 8) + b[0];
  }

  return n;
}


uint64_t read_uint64_le(file_data_t *fd, unsigned ofs)
{
  uint64_t n = 0;

  if(ofs < fd->size + 4) {
    n = ((uint64_t) read_uint32_le(fd, ofs + 4) << 32) + read_uint32_le(fd, ofs);
  }

  return n;
}


// Parse hex number of exactly len bytes.
//
// Used in string parser for \xNN, \uNNN, \UNNNNNNNN.
//
int get_hex(char *s, unsigned len, unsigned *val)
{
  unsigned u;
  char s2[len + 1];

  if(!s || !len) return 0;
  strncpy(s2, s, len);
  s2[len] = 0;

  u = strtoul(s2, &s, 16);
  if(!*s) {
    if(val) *val = u;
    return 1;
  }

  return 0;
}


char *utf8_encode(unsigned uc)
{
  static char buf[7];
  char *s = buf;

  uc &= 0x7fffffff;

  if(uc < 0x80) {			// 7 bits
    *s++ = uc;
  }
  else {
    if(uc < (1 << 11)) {		// 11 (5 + 6) bits
      *s++ = 0xc0 + (uc >> 6);
      goto utf8_encode_2;
    }
    else if(uc < (1 << 16)) {		// 16 (4 + 6 + 6) bits
      *s++ = 0xe0 + (uc >> 12);
      goto utf8_encode_3;
    }
    else if(uc < (1 << 21)) {		// 21 (3 + 6 + 6 + 6) bits
      *s++ = 0xf0 + (uc >> 18);
      goto utf8_encode_4;
    }
    else if(uc < (1 << 26)) {		// 26 (2 + 6 + 6 + 6 + 6) bits
      *s++ = 0xf8 + (uc >> 24);
      goto utf8_encode_5;
    }
    else {				// 31 (1 + 6 + 6 + 6 + 6 + 6) bits
      *s++ = 0xfc + (uc >> 30);
    }

    *s++ = 0x80 + ((uc >> 24) & ((1 << 6) - 1));

    utf8_encode_5:
      *s++ = 0x80 + ((uc >> 18) & ((1 << 6) - 1));

    utf8_encode_4:
      *s++ = 0x80 + ((uc >> 12) & ((1 << 6) - 1));

    utf8_encode_3:
      *s++ = 0x80 + ((uc >> 6) & ((1 << 6) - 1));

    utf8_encode_2:
      *s++ = 0x80 + (uc & ((1 << 6) - 1));
  }

  *s = 0;

  return buf;
}


// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
// Decode utf8 sequence.
//
// a) if s points to a valid utf8 sequence:
//  - returns unicode char (a non-negative number)
//  - s is updated to point past utf8 char
//
// b) if s does not point to a valid utf8 sequence
//  - returns negated first byte
//  - s is incremented by 1
//
int utf8_decode(char **s)
{
  unsigned char *p;
  int c;
  unsigned u, l;

  if(!s || !*s) return 0;

  p = (uint8_t *) *s;

  u = *p++;

  if(u >= 0x80) {
    if(u < 0xc0 || u >= 0xfe) {
      *s = (char *) p;
      return -(int) u;
    }
    l = 1;
    if(u < 0xe0) {
      c = u & 0x1f;
    }
    else if(u < 0xf0) {
      c = u & 0x0f;
      l = 2;
    }
    else if(u < 0xf8) {
      c = u & 0x07;
      l = 3;
    }
    else if(u < 0xfc) {
      c = u & 0x03;
      l = 4;
    }
    else if(u < 0xfe) {
      c = u & 0x01;
      l = 5;
    }
    while(l--) {
      u = *p++;
      if(u < 0x80 || u >= 0xc0) {
        u = (uint8_t) **s;
        (*s)++;
        return -(int) u;
      }
      c = (c << 6) + (int) (u & 0x3f);
    }
  }
  else {
    c = (int) u;
  }

  *s = (char *) p;

  return c;
}


char *utf8_quote(unsigned uc)
{
  static char buf[16];

  if(uc == '\t') {
    strcpy(buf, "\\t");
  }
  else if(uc == '\n') {
    strcpy(buf, "\\n");
  }
  else if(uc == '\\') {
    strcpy(buf, "\\\\");
  }
  else if(uc == '\'') {
    strcpy(buf, "\\'");
  }
  else if(uc < ' ' || uc == 0x7f) {
    sprintf(buf, "\\x%02x", uc);
  }
  else if(uc >= ' ' && uc < 0x7f) {
    buf[0] = uc;
    buf[1] = 0;
  }
  else if(uc < 0xffff) {
    sprintf(buf, "\\u%04x", uc);
  }
  else {
    sprintf(buf, "\\U%08x", uc);
  }

  return buf;
}


char *next_word(char **ptr, int *len, int *line)
{
  char *s, *start, *utf8;
  int is_str, is_comment;
  static char word[0x1000];
  unsigned u, n = 0;
  char qc = 0;

  s = *ptr;

  *word = 0;

  if(len) *len = (int) n;

  while(*s && isspace(*s)) if(*s++ == '\n') (*line)++;

  if(!*s) {
    *ptr = s;
    return word;
  }

  start = s;

  qc = *start;
  is_str = qc == '"' || qc == '\'' ? 1 : 0;
  is_comment = qc == COMMENT_CHAR ? 1 : 0;

  if(is_comment) {
    while(*s && *s != '\n') s++;
  }
  else if(is_str) {
    *word = *s++;
    for(n = 1; n < sizeof word - 1; n++) {
      if(!*s) break;
      if(*s == qc) { s++; break; }
      if(*s == '\\') {
        s++;
        switch(*s) {
          case 0:
            word[n++] = '\\';
            break;

          case 'n':
            word[n] = '\n';
            break;
          
          case 't':
            word[n] = '\t';
            break;
          
          case '0':
            if(
              s[0] >= '0' && s[0] <= '7' &&
              s[1] >= '0' && s[1] <= '7' &&
              s[2] >= '0' && s[2] <= '7'
            ) {
              word[n] = ((s[0] - '0') << 6) + ((s[1] - '0') << 3) + (s[2] - '0');
              s += 2;
            }
            else {
              word[n] = *s;
            }
            break;
          
          case 'x':
            if(get_hex(s + 1, 2, &u)) {
              s += 2;
              word[n] = u;
            }
            else {
              word[n++] = '\\';
              word[n] = *s;
            }
            break;
          
          case 'u':
            if(get_hex(s + 1, 4, &u)) {
              s += 4;
              utf8 = utf8_encode(u);
              while(*utf8) word[n++] = *utf8++;
              n--;
            }
            else {
              word[n++] = '\\';
              word[n] = *s;
            }
            break;
          
          case 'U':
            if(get_hex(s + 1, 8, &u)) {
              s += 8;
              utf8 = utf8_encode(u);
              while(*utf8) word[n++] = *utf8++;
              n--;
            }
            else {
              word[n++] = '\\';
              word[n] = *s;
            }
            break;
          
          default:
            word[n] = *s;
        }
        s++;
      }
      else {
        word[n] = *s++;
      }
    }
    word[n] = 0;
  }
  else {
    while(*s && !isspace(*s)) s++;
  }

  if(!is_str) {
    n = (unsigned) (s - start);
    if(n >= sizeof word) n = sizeof word - 1;
    strncpy(word, start, n);
    word[n] = 0;
  }

  *ptr = s;

  if(len) *len = (int) n;

  return word;
}


int parse_include_comment(char *comment, file_data_t *fd)
{
  char arg0[256], arg1[256];

  if(
    sscanf(comment, " %255s %255s", arg0, arg1) == 2 &&
    !strcmp(arg0, "include")
  ) {
    // if(opt.verbose) fprintf(stderr, "including \"%s\"\n", arg1);
    int err = read_file(arg1, fd);

    if(err || !fd->data) return 1;

    // add '\0' to make date 0-terminated string
    add_data(fd, "", 1);
  }
  else {
    *fd = (file_data_t) { };
  }

  return 0;
}


int find_in_dict(dict_list_t *dict_list, char *name)
{
  unsigned u;

  for(u = 0; u < dict_list->size; u++) {
    if(dict_list->entries[u].name && !strcmp(name, dict_list->entries[u].name)) return (int) u;
  }

  return -1;
}


unsigned usize(uint64_t val)
{
  unsigned len = 0;

  while(val) {
    val >>= 8;
    len++;
  }

  return len;
}


unsigned isize(int64_t val)
{
  unsigned len = 1;

  if(val == 0) return 0;

  while((val >> 7) && (val >> 7) != -1L) {
    val >>= 8;
    len++;
  };

  return len;
}


int translate(code_list_t *code_list, unsigned pass)
{
  int is_signed;
  code_t *c;
  unsigned u, ofs = 0, len, lenx;
  int changed = 0;

  if(pass == 0) {
    changed = 1;
    for(u = 0; u < code_list->size; u++) {
      c = code_list->entries + u;

      if(c->skip) continue;

      c->ofs = ofs;

      is_signed = 0;
      switch(c->type) {
        case t_skip:
          c->size = 0;
          break;

        case t_int:
          is_signed = 1;

        case t_nil:
        case t_bool:
        case t_prim:
        case t_comment:
        case t_string:
        case t_word:
        case t_ref:
        case t_get:
        case t_set:
          if(c->value.p) {
            if(!TYPE_EXPECTS_DATA(c->type)) {
              fprintf(stderr, "Internal oops %d: type %d needs memory range\n", __LINE__, c->type);
              exit(9);
            }
            lenx = c->value.p_len;
            if(lenx < 12) {
              c->size = lenx + 1;
              c->enc = malloc(c->size);
              memcpy(c->enc + 1, c->value.p, lenx);
              c->enc[0] = c->type + (lenx << 4);
            }
            else {
              // len is at least 1 since lenx is != 0
              len = usize(lenx);
              if(len > 4) {
                fprintf(stderr, "Internal oops %d: type %d memory range is too large\n", __LINE__, c->type);
                exit(11);
              }
              c->size = lenx + len + 1;
              c->enc = malloc(c->size);
              c->enc[0] = c->type + ((len + 11) << 4);
              encode_number(c->enc + 1, lenx, len);
              memcpy(c->enc + 1 + len, c->value.p, lenx);
            }
          }
          else {
            if(TYPE_EXPECTS_DATA(c->type)) {
              fprintf(stderr, "Internal oops %d: type %d misses memory range\n", __LINE__, c->type);
              exit(10);
            }
            len = is_signed ? isize((int64_t) c->value.u) : usize(c->value.u);
            if(c->value.u < 8) {
              c->size = 1;
              c->enc = malloc(c->size);
              c->enc[0] = c->type + (c->value.u << 4);
            }
            else {
              // len is at least 1 since c->value.u is != 0
              c->size = len + 1;
              c->enc = malloc(c->size);
              c->enc[0] = c->type + ((len - 1 + 8) << 4);
              encode_number(c->enc + 1, c->value.u, len);
            }
            if(
              !opt.encode_code_end &&
              c->type == t_prim &&
              c->value.u == prim_idx_code_end
            ) {
              c->size = 0;
            }
          }
          break;

        case t_code:
          // dummy value; real value encoded in else branch below during later passes (pass != 0)
          c->size = 1;
          break;

        default:
          fprintf(stderr, "Internal oops %d: type %d not allowed\n", __LINE__, c->type);
          exit(8);
      }

      ofs += c->size;
    }
  }
  else {
    for(u = 0; u < code_list->size; u++) {
      c = code_list->entries + u;

      if(c->skip) continue;

      if(c->ofs != ofs) changed = 1;
      c->ofs = ofs;

      if(c->xref_to) {
        unsigned dist = c->ofs - code_list->entries[c->xref_to].ofs;
        unsigned xlen = usize(dist);
        if(dist < 8) {
          if(1 < c->size || c->type == t_xref) {
            c->size = 1;
            c->enc = malloc(c->size);
            c->enc[0] = t_xref + (dist << 4);
            c->type = t_xref;
          }
        }
        else {
          if(xlen + 1 < c->size || c->type == t_xref) {
            c->enc[0] = t_xref + ((xlen - 1 + 8) << 4);
            encode_number(c->enc + 1, dist, xlen);
            c->size = xlen + 1;
            c->type = t_xref;
          }
        }
      }

      if(c->type == t_code) {
        // c->jmp_to: index of instruction *after* closing '}'
        lenx = c->jmp_to;
        // we want to encode the length of the code blob, starting *after*
        // the current instruction
        if(lenx >= code_list->size || u >= code_list->size - 1 || code_list->entries[lenx].ofs < c[1].ofs) {
          fprintf(stderr, "Internal error %d\n", __LINE__);
          log_code(code_list, stderr, 1);
          exit(11);
        }
        lenx = code_list->entries[lenx].ofs - c[1].ofs;
        if(lenx < 12) {
          c->size = 1;
          c->enc = malloc(c->size);
          c->enc[0] = c->type + (lenx << 4);
        }
        else {
          len = usize(lenx);
          if(c->size != len + 1) changed = 1;
          c->size = len + 1;
          if(c->enc) free(c->enc);
          c->enc = malloc(c->size);
          c->enc[0] = c->type + ((len + 11) << 4);
          encode_number(c->enc + 1, lenx, len);
        }
      }

      ofs += c->size;
    }
  }

  return changed;
}


int compile(file_data_t *fd, code_list_t *code_list, dict_list_t *dict_list, FILE *log_file)
{
  int err = 0;

  if(!err && opt.optimize) err = optimize(code_list, dict_list, log_file);

  check_vocabulary(dict_list, opt.verbose && log_file ? log_file : stderr);

  if(!err) err = encode_code(code_list, log_file);

  if(!err) err = write_code(fd, code_list, log_file);

  return err;
}


// Insert gfxboot magic instruction.
//
// This is technically a comment that serves as 8 bytes file magic at the
// start of binary code.
//
int init_code_list(code_list_t *code_list)
{
  code_t *c = new_code(code_list);
  c->type = t_comment;
  c->value.p_len = 7;
  c->value.p = calloc(1, 7);
  encode_number(c->value.p, GFXBOOT_MAGIC, 7);
  c->name = strdup("# gfxboot magic");

  translate(code_list, 0);

  return 0;
}


// Setup initial dictionary with primitive words.
//
int init_dict_list(dict_list_t *dict_list)
{
  for(unsigned u = 0; u < PRIM_WORDS; u++) {
    dict_t *d = new_dict(dict_list);
    d->type = t_prim;
    d->value.u = u;
    d->name = strdup(prim_names[u]);
  }

  return 0;
}


// Free dictionary.
//
int free_dict_list(dict_list_t *dict_list)
{
  if(!dict_list) return 0;

  for(unsigned u = 0; u < dict_list->size; u++) {
    dict_t *d = dict_list->entries + u;
    free(d->name);
    free(d->value.p);
  }

  free(dict_list->entries);

  *dict_list = (dict_list_t) {};

  return 0;
}


// Run code optimization.
//
// Run several optimization passes until there are no further changes.
//
int optimize(code_list_t *code_list, dict_list_t *dict_list, FILE *log_file)
{
  unsigned u;

  if(opt.verbose >= 3 && log_file) fprintf(log_file, "# searching for unused code:\n");

  for(u = 0; u < MAX_OPTIMIZATION_PASSES; u++) {
    if(opt.verbose >= 3 && log_file) fprintf(log_file, "# pass %u\n", u + 1);
    if(!optimize_code(code_list, dict_list, log_file)) break;
  }

  if(opt.verbose >= 3 && log_file) fprintf(log_file, "# %u optimization passes\n", u + 1);

  if(opt.verbose >= 3 && log_file) fprintf(log_file, "# searching for unused dictionary entries:\n");
  optimize_dict(code_list, dict_list, log_file);

  return 0;
}


// Warn about words that are not explicitly defined.
//
int check_vocabulary(dict_list_t *dict_list, FILE *log_file)
{
  unsigned shown = 0;

  for(unsigned u = 0; u < dict_list->size; u++) {
    char *name = dict_list->entries[u].name;
    int name_len = strlen(name);

    // do not warn about missing names starting and ending in 2 underscores (e.g. "__foo__")
    if(
      name_len > 4 &&
      name[0] == '_' &&
      name[1] == '_' &&
      name[name_len - 2] == '_' &&
      name[name_len - 1] == '_'
    ) {
      continue;
    }

    if(
      dict_list->entries[u].type == t_nil && !dict_list->entries[u].value.u
    ) {
      if(!shown) {
        fprintf(log_file, "Undefined words:");
        shown = 1;
      }
      else {
        fprintf(log_file, ",");
      }
      fprintf(log_file, " %s", name);
    }
  }
  if(shown) {
    fprintf(log_file, "\n");
  }

  return 0;
}


// Encode code list entries to byte code.
//
int encode_code(code_list_t *code_list, FILE *log_file)
{
  unsigned u;

  for(u = 0; u < MAX_ENCODING_PASSES; u++) {
    if(!translate(code_list, u)) break;
  }

  if(opt.verbose >= 3 && log_file) fprintf(log_file, "# %u encoding passes\n", u + 1);

  if(u == MAX_ENCODING_PASSES) {
    fprintf(stderr, "error: code translation does not converge\n");

    return 1;
  }

  return 0;
}


// Write encoded code to internal data area.
//
int write_code(file_data_t *fd, code_list_t *code_list, FILE *log_file)
{
  for(unsigned u = 0; u < code_list->size; u++) {
    code_t *c = code_list->entries + u;

    if(c->skip) continue;

    if((!c->enc) && c->type != t_skip) {
      fprintf(stderr, "error: invalid code list\n");

      return 1;
    }
    add_data(fd, c->enc, c->size);
  }

  return 0;
}


// Parse file.
//
// Note: this function modifies *fd - it appends one 0 byte.
//
int parse_source(code_list_t *code_list, dict_list_t *dict_list, file_data_t *fd)
{
  char *word;
  file_data_t cfg[MAX_INCLUDE];
  file_data_t incl;
  int i;
  unsigned word_len;
  dict_t *d;
  code_t *c, *c1;
  char *s;
  int incl_level = 0;
  int line = 1;

  // track indentation separately
  unsigned indent_code = 0;
  unsigned indent_array = 0;
  unsigned indent_hash = 0;

  add_data(fd, "", 1);
  cfg[incl_level] = *fd;

  if(!cfg[incl_level].ptr) {
    fprintf(stderr, "error: no source file\n");

    return 1;
  }

  if(opt.verbose >= 2) {
    c = new_code(code_list);
    c->line = line;
    c->incl_level = incl_level;
    c->type = t_skip;
    c->skip = 1;
    asprintf(&c->name, "# file %s", cfg[incl_level].name);
  }

  while(*cfg[incl_level].ptr || incl_level) {
    if(!*cfg[incl_level].ptr) {
      incl_level--;
      line = cfg[incl_level].line;
    }
    word = next_word((char **) &cfg[incl_level].ptr, &word_len, &line);	// unsigned char **
    if(!word || !word_len) continue;

    if(word[0] == COMMENT_CHAR) {
      if(word[1] == COMMENT_CHAR) {
        incl.ptr = NULL;
        if(parse_include_comment(word + 2, &incl)) return 1;
        if(incl.ptr) {
          if(incl_level == MAX_INCLUDE - 1) {
            fprintf(stderr, "error: include level exceeded\n");
            return 1;
          }
          else {
            cfg[incl_level].line = line;
            cfg[++incl_level] = incl;
            line = 1;
            if(opt.verbose >= 2) {
              c = new_code(code_list);
              c->line = line;
              c->incl_level = incl_level;
              c->type = t_skip;
              c->skip = 1;
              asprintf(&c->name, "# include %s", cfg[incl_level].name);
            }
          }
        }
      }
      continue;
    }

    c = new_code(code_list);
    c->line = line;
    c->incl_level = incl_level;

    if(*word == '"') {
      c->type = t_string;
      c->value.p = calloc(1, word_len);
      c->value.p = memcpy(c->value.p, word + 1, word_len - 1);
      c->value.p_len = word_len - 1;
    }
    else if(*word == '\'') {
      char *s = word + 1;
      int uc = utf8_decode(&s);
      if(uc >= 0 && !*s) {
        c->type = t_int;
        c->value.u = (unsigned) uc;
        asprintf(&c->name, "'%s'", utf8_quote((unsigned) uc));
      }
      else {
        fprintf(stderr, "syntax error: invalid char constant in line %d\n", line);
        return 1;
      }
    }
    else if(*word == '/') {
      c->name = strdup(word + 1);

      c->type = t_ref;

      if((i = find_in_dict(dict_list, word + 1)) == -1) {
        d = new_dict(dict_list);
        d->type = t_nil;
        d->value.u = 1;		// mark as defined
        d->value.p = strdup(word + 1);
        d->value.p_len = strlen(word + 1);
        d->name = strdup(word + 1);
        c->value.u = dict_list->size - 1;
      }
      else {
        if(dict_list->entries[i].type == t_nil && !dict_list->entries[i].value.u) {
          dict_list->entries[i].value.u = 1;	// mark as defined
        }
        c->value.u = (unsigned) i;
      }

      c->value.p = strdup(word + 1);
      c->value.p_len = strlen(word + 1);
    }
    else if(*word == '.') {
      c->name = strdup(word + 1);
      c->type = t_get;
      c->value.p = strdup(word + 1);
      c->value.p_len = strlen(word + 1);
    }
    else if(*word == '=') {
      c->name = strdup(word + 1);
      c->type = t_set;

      if((i = find_in_dict(dict_list, word + 1)) == -1) {
        d = new_dict(dict_list);
        d->type = t_nil;
        d->value.u = 1;		// mark as defined
        d->value.p = strdup(word + 1);
        d->value.p_len = strlen(word + 1);
        d->name = strdup(word + 1);
        c->value.u = dict_list->size - 1;
      }
      else {
        if(dict_list->entries[i].type == t_nil && !dict_list->entries[i].value.u) {
          dict_list->entries[i].value.u = 1;	// mark as defined
        }
        c->value.u = (unsigned) i;
      }

      c->value.p = strdup(word + 1);
      c->value.p_len = strlen(word + 1);
    }
    else if(!strcmp(word, prim_names[prim_idx_code_start])) {
      c->type = t_code;
      c->name = strdup(word);
    }
    else if(!strcmp(word, prim_names[prim_idx_code_end])) {
      c->type = t_prim;
      c->value.u = prim_idx_code_end;
      c->name = strdup(word);
      for(c1 = c; c1 >= code_list->entries; c1--) {
        if(c1->type == t_code && !c1->jmp_to) {
          // point _after_ "}"
          c1->jmp_to = (unsigned) (c - code_list->entries) + 1;
          break;
        }
      }
      if(c1 < code_list->entries) {
        fprintf(stderr, "syntax error: no matching \"{\" for \"}\" in line %d\n", line);
        return 1;
      }
    }
    else {
      c->name = strdup(word);

      i = find_in_dict(dict_list, word);

      if(i == -1) {
        uint64_t val = strtoull(word, &s, 0);
        if(*s) {
          if(!strcmp(s, "nil")) {
            c->type = t_nil;
            c->value.u = 0;
          }
          else if(!strcmp(s, "true")) {
            c->type = t_bool;
            c->value.u = 1;
          }
          else if(!strcmp(s, "false")) {
            c->type = t_bool;
            c->value.u = 0;
          }
          else {
            d = new_dict(dict_list);
            d->type = t_nil;
            d->name = strdup(word);
            c->type = t_word;
            c->value.u = dict_list->size - 1;
            c->value.p = strdup(word);
            c->value.p_len = strlen(word);
          }
        }
        else {
          c->type = t_int;
          c->value.u = val;
        }
      }
      else {
        c->type = t_word;
        c->value.u = (unsigned) i;
        c->value.p = strdup(word);
        c->value.p_len = strlen(word);
      }
    }

    c->indent = indent_code + indent_array + indent_hash;

    // update indentation
    if(c->type == t_code) inc_indentation(&indent_code);
    if(c->type == t_word || c->type == t_prim) {
      if(!strcmp(c->name, prim_names[prim_idx_code_end])) dec_indentation(&indent_code, c);
      if(!strcmp(c->name, prim_names[prim_idx_array_start])) inc_indentation(&indent_array);
      if(!strcmp(c->name, prim_names[prim_idx_array_end])) dec_indentation(&indent_array, c);
      if(!strcmp(c->name, prim_names[prim_idx_hash_start])) inc_indentation(&indent_hash);
      if(!strcmp(c->name, prim_names[prim_idx_hash_end])) dec_indentation(&indent_hash, c);
    }
  }

  return 0;
}


// Remove deleted dictionary entries.
//
void optimize_dict(code_list_t *code_list, dict_list_t *dict_list, FILE *log_file)
{
  unsigned u, old_ofs, new_ofs;

  for(old_ofs = new_ofs = 0; old_ofs < dict_list->size; old_ofs++) {
    if(dict_list->entries[old_ofs].del) continue;
    if(old_ofs != new_ofs) {
      if(opt.verbose >= 3 && log_file) fprintf(log_file, "#   rename %u -> %u\n", old_ofs, new_ofs);
      dict_list->entries[new_ofs] = dict_list->entries[old_ofs];
      for(u = 0; u < code_list->size; u++) {
        if(
          (
            code_list->entries[u].type == t_word ||
            code_list->entries[u].type == t_ref
          ) &&
          code_list->entries[u].value.u == old_ofs
        ) {
          code_list->entries[u].value.u = new_ofs;
        }
      }
    }
    new_ofs++;
  }
  if(opt.verbose >= 3 && log_file && new_ofs != old_ofs) {
    fprintf(log_file, "# new dictionary size %d (%d - %d)\n", new_ofs, old_ofs, old_ofs - new_ofs);
  }

  dict_list->size = new_ofs;
}


// Go to next non-deleted instruction.
//
// Starting at pos, look for next instruction that is not t_skip.
//
// Return index of next code entry that is not t_skip.
// If there is none, return index of last code entry.
//
unsigned next_code(code_list_t *code_list, unsigned pos)
{
  if(!code_list->size) return 0;

  while(pos < code_list->size && (code_list->entries[pos].skip || code_list->entries[pos].type == t_skip)) pos++;

  if(pos >= code_list->size) pos = code_list->size - 1;

  return pos;
}


// Find code list entry for a given offset.
//
// Return pointer to code entry or NULL if not found.
//
code_t *find_code_by_ofs(code_list_t *code_list, unsigned ofs)
{
  for(unsigned u = 0; u < code_list->size; u++) {
    if(code_list->entries[u].ofs == ofs) return code_list->entries + u;
  }

  return NULL;
}


// Run single code optimization pass.
//
int optimize_code(code_list_t *code_list, dict_list_t *dict_list, FILE *log_file)
{
  unsigned u;
  int changed = 0, ind = 0;
  code_t *c;

  // reset dictionary state
  for(u = 0; u < dict_list->size; u++) {
    dict_t *d = dict_list->entries + u;
    d->def = d->def_idx = d->ref = d->ref_idx = d->ref0 = d->ref0_idx = 0;
  }

  for(u = 0; u < code_list->size; u++) {
    c = code_list->entries + u;

    switch(c->type) {
      case t_code:
        ind++;
        break;

      case t_prim:
        if(c->value.u == prim_idx_code_end) {
          if(!ind) {
            fprintf(stderr, "Warning: nesting error at line %d\n", c->line);
          }
          ind--;
        }
        break;

      case t_word:
        if(c->value.u < dict_list->size) {
          dict_t *d = dict_list->entries + c->value.u;
          d->ref++;
          d->ref_idx = (int) u;
          d->ref_ind = ind;
          if(ind == 0 && !d->ref0) {
            d->ref0 = 1;
            d->ref0_idx = (int) u;
          }
        }
        break;

      case t_ref:
        if(c->value.u < dict_list->size) {
          dict_t *d = dict_list->entries + c->value.u;
          d->def++;
          d->def_idx = (int) u;
          d->def_ind = ind;
        }
        break;

      default:
        break;
    }
  }

  if(opt.optimize >= 2) changed |= optimize_code1(code_list, dict_list, log_file);
  if(opt.optimize >= 3) changed |= optimize_code2(code_list, dict_list, log_file);
  if(opt.optimize >= 3) changed |= optimize_code3(code_list, dict_list, log_file);
  if(opt.optimize >= 3) changed |= optimize_code5(code_list, dict_list, log_file);
  if(opt.optimize >= 3) changed |= optimize_code4(dict_list, log_file);
  // must always be the last step
  if(opt.optimize >= 1) changed |= optimize_code6(code_list, log_file);

  return changed;
}


// Find and replace references to primitive words.
//
// The word is replaced by its primitive if it has not been explicitly
// redefined anywhere.
//
// This is relatively safe to do.
//
// It will fail when words are dynamically created with the same name as a
// primitive word in the dictionary. The optimization code will miss that
// the word is used in this case.
//
// Examples:
//
//   400 2 mul
//   /mul { div } def 400 2 mul		# safe; mul will be div in the 2nd instance
//
//   20 10 max
//   /m "ax" add { min } def 20 10 max	# not safe; assumes max is still max
//
// Stack change:
//
//   ( -- 10 20 200 800 ) - expected (not optimized)
//   ( -- 20 20 200 800 ) - when optimized
//
int optimize_code1(code_list_t *code_list, dict_list_t *dict_list, FILE *log_file)
{
  int changed = 0;

  for(unsigned u = 0; u < dict_list->size; u++) {
    dict_t *d = dict_list->entries + u;
    if(
      u < PRIM_WORDS &&
      !d->del &&
      d->def == 0 &&
      d->ref &&
      d->type == t_prim
    ) {
      if(opt.verbose >= 3 && log_file) fprintf(log_file, "#   replacing %s\n", d->name);

      for(unsigned v = 0; v < code_list->size; v++) {
        code_t *c = code_list->entries + v;
        if(c->type == t_word && c->value.u == u) {
          c->type = d->type;
          c->value.u = d->value.u;
          c->value.p = NULL;
          c->value.p_len = 0;
        }
      }

      changed = 1;
    }
  }

  return changed;
}


// Remove definitions of words if they are unused.
//
// Definitions like:
//
//   /foo 123 def
//   /foo "abc" def
//   /foo /bar def
//
// are removed if foo is otherwise unused.
//
// This is relatively safe to do.
//
// It will fail when words are dynamically created. The optimization code
// will miss that the word is used in this case.
//
int optimize_code2(code_list_t *code_list, dict_list_t *dict_list, FILE *log_file)
{
  int changed = 0;

  for(unsigned u = 0; u < dict_list->size; u++) {
    dict_t *d = dict_list->entries + u;
    if(
      u >= PRIM_WORDS &&
      !d->del &&
      !d->ref &&
      d->def == 1 &&
      d->type == t_nil
    ) {
      unsigned v = (unsigned) d->def_idx;

      code_t *c0 = code_list->entries + v;
      code_t *c1 = code_list->entries + (v = next_code(code_list, v + 1));
      code_t *c2 = code_list->entries + (v = next_code(code_list, v + 1));

      if(
        c0->type == t_ref &&
        c0->value.u == u &&
        (
          c1->type == t_nil ||
          c1->type == t_int ||
          c1->type == t_bool ||
          c1->type == t_string ||
          c1->type == t_ref
        ) &&
        c2->type == t_prim &&
        !strcmp(dict_list->entries[c2->value.u].name, "def")
      ) {
        if(opt.verbose >= 3 && log_file) fprintf(log_file, "#   defined but unused: %s (index %u)\n", d->name, u);
        if(opt.verbose >= 3 && log_file) fprintf(log_file, "#   deleting code: %u - %u\n", d->def_idx, v);

        c0->type = c1->type = c2->type = t_skip;

        d->del = 1;

        changed = 1;
      }
    }
  }

  return changed;
}


// Remove definitions of code blocks if they are unused.
//
// Definitions like:
//
//   /foo { ... } def
//
// are removed if foo is otherwise unused.
//
// This is relatively safe to do.
//
// It will fail when words are dynamically created. The optimization code
// will miss that the word is used in this case.
//
int optimize_code3(code_list_t *code_list, dict_list_t *dict_list, FILE *log_file)
{
  int changed = 0;

  for(unsigned u = 0; u < dict_list->size; u++) {
    dict_t *d = dict_list->entries + u;
    if(
      u >= PRIM_WORDS &&
      !d->del &&
      !d->ref &&
      d->def == 1 &&
      d->type == t_nil
    ) {
      unsigned v = (unsigned) d->def_idx;

      code_t *c0 = code_list->entries + v;
      code_t *c1 = code_list->entries + next_code(code_list, v + 1);

      if(c1 == c0) continue;

      if(
        c0->type == t_ref &&
        c0->value.u == u &&
        c1->type == t_code &&
        code_list->entries[v = next_code(code_list, c1->value.u)].type == t_prim &&
        !strcmp(dict_list->entries[code_list->entries[v].value.u].name, "def") &&
        v > (unsigned) d->def_idx
      ) {
        if(opt.verbose >= 3 && log_file) fprintf(log_file, "#   defined but unused: %s (index %u)\n", d->name, u);
        if(opt.verbose >= 3 && log_file) fprintf(log_file, "#   deleting code: %u - %u\n", d->def_idx, v);

        for(unsigned k = (unsigned) d->def_idx; k <= v; k++) code_list->entries[k].type = t_skip;

        d->del = 1;

        changed = 1;
      }
    }
  }

  return changed;
}


// Find and remove unused entries from dictionary.
//
// This is relatively safe to do.
//
// It will fail when words are dynamically created. The optimization code
// will miss that the word is used in this case.
//
int optimize_code4(dict_list_t *dict_list, FILE *log_file)
{
  int changed = 0;

  for(unsigned u = 0; u < dict_list->size; u++) {
    dict_t *d = dict_list->entries + u;
    if(
      u >= PRIM_WORDS &&
      !d->del &&
      !d->ref &&
      !d->def
    ) {
      if(opt.verbose >= 3 && log_file) fprintf(log_file, "#   unused: %s (index %u)\n", d->name, u);

      d->del = 1;

      changed = 1;
    }
  }

  return changed;
}


// Replace references to constant scalar global vars by their value.
//
// Definitions like:
//
//   /foo 10 def ... foo
//
// will be replaced by
//
//   /foo 10 def ... 10
//
// This is relatively safe to do.
//
// It will fail when words are dynamically re-assigned. The optimization
// code will miss that the word's value may have changed in this case.
//
// Examples:
//
//   /foo 10 def foo
//   /foo 20 def foo		# safe, notices foo is redefined, so foo is not a constant
//
//   /bar 100 def bar
//   /b "ar" add 200 def bar	# not safe; does not notice bar is redefined, assumes bar can be replaced by 100
//
// Stack change:
//
//   ( -- 200 100 20 10 ) - expected (not optimized)
//   ( -- 100 100 20 10 ) - when optimized
//
int optimize_code5(code_list_t *code_list, dict_list_t *dict_list, FILE *log_file)
{
  int changed = 0;

  for(unsigned u = 0; u < dict_list->size; u++) {
    dict_t *d = dict_list->entries + u;

    if(
      u >= PRIM_WORDS &&
      !d->del &&
      d->def == 1 &&
      d->def_ind == 0 &&
      (
        !d->ref0 ||
        d->ref0_idx >  d->def_idx
      ) &&
      d->type == t_nil
    ) {
      unsigned v = (unsigned) d->def_idx;

      code_t *c0 = code_list->entries + v;
      code_t *c1 = code_list->entries + (v = next_code(code_list, v + 1));
      code_t *c2 = code_list->entries + (v = next_code(code_list, v + 1));

      if(
        c0->type == t_ref &&
        c0->value.u == u &&
        (
          c1->type == t_nil ||
          c1->type == t_int ||
          c1->type == t_bool
        ) &&
        c2->type == t_prim &&
        !strcmp(dict_list->entries[c2->value.u].name, "def")
      ) {
        if(opt.verbose >= 3 && log_file) fprintf(log_file, "#   global constant: %s (index %u)\n", d->name, u);
        if(opt.verbose >= 3 && log_file) fprintf(log_file, "#   replacing %s with %s\n", d->name, c1->name);

        for(unsigned k = 0; k < code_list->size; k++) {
          code_t *c = code_list->entries + k;
          if(c->type == t_word && c->value.u == u) {
            c->type = c1->type;
            c->value = c1->value;
            if(c->type == t_int) {
              char *s = NULL;
              asprintf(&s, "%s # %s", c1->name, c->name);
              free(c->name);
              c->name = s;
            }
            else if(c->type == t_bool) {
              char *s = NULL;
              asprintf(&s, "%s # %s", c->value.u ? "true" : "false", c->name);
              free(c->name);
              c->name = s;
            }
            else if(c->type == t_nil) {
              char *s = NULL;
              asprintf(&s, "nil # %s", c->name);
              free(c->name);
              c->name = s;
            }
          }
        }

        d->del = 1;

        if(opt.verbose >= 3 && log_file) fprintf(log_file, "#   deleting code: %u - %u\n", d->def_idx, v);
        c0->type = c1->type = c2->type = t_skip;

        changed = 1;
      }
    }
  }

  return changed;
}


// Optimize code size by replacing identical strings by references to the
// first occurence of that string.
//
int optimize_code6(code_list_t *code_list, FILE *log_file)
{
  int changed = 0;
  code_t *c, *c_ref;

  if(opt.verbose >= 3 && log_file) fprintf(log_file, "#   looking for cross references\n");

  for(unsigned u = 0; u < code_list->size; u++) {
    c_ref = code_list->entries + u;

    if(c_ref->xref_to) continue;

    if(
      c_ref->type == t_string ||
      c_ref->type == t_word ||
      c_ref->type == t_ref ||
      c_ref->type == t_get ||
      c_ref->type == t_set
    ) {
      for(unsigned v = u + 1; v < code_list->size; v++) {
        c = code_list->entries + v;

        if(
          !c->xref_to &&
          c->type == c_ref->type &&
          c_ref->value.p && c->value.p &&
          c_ref->value.p_len == c->value.p_len &&
          !memcmp(c->value.p, c_ref->value.p, c->value.p_len)
        ) {
          c->xref_to = u;

          if(opt.verbose >= 3 && log_file) fprintf(log_file, "xref: %u = %u name = >%s<\n", v, u, c->name);

          changed = 1;
        }
      }
    }
  }

  return changed;
}


// Print code list to log file.
//
// style:
//   - 0: minimal output, generates valid source code
//   - 1: full listing showing internal representation
//
// Setting opt.verbose implicitly triggers generating a full log.
//
int log_code(code_list_t *code_list, FILE *log_file, int style)
{
  int err = 0;

  int i, j, line = 0, incl_level = 0;
  char *s;

  unsigned hex_len;

  int full_log = style || opt.verbose;

  if(!log_file) return err;

  for(i = j = 0; i < (int) code_list->size; i++) {
    if(code_list->entries[i].skip || code_list->entries[i].type == t_skip) j++;
  }

  if(full_log) {
    fprintf(log_file, "# - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -\n");
    fprintf(log_file, "# code: %d entries (%d - %d)\n", (int) code_list->size - j, code_list->size, j);

    fprintf(log_file, "# - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -\n");
    fprintf(log_file, "# line i %soffset   type   hex                      word\n", opt.verbose ? "index  " : "");

    fprintf(log_file, "# - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -\n");
  }

  for(i = 0; i < (int) code_list->size; i++) {
    if((code_list->entries[i].skip || code_list->entries[i].type == t_skip) && !opt.verbose) continue;
    if(code_list->entries[i].type == t_comment && !full_log) continue;
    if(full_log) {
      if((line != code_list->entries[i].line || incl_level != code_list->entries[i].incl_level) && code_list->entries[i].line) {
        line = code_list->entries[i].line;
        incl_level = code_list->entries[i].incl_level;
        fprintf(log_file, "%6d", line);
        if(incl_level) {
          fprintf(log_file, " %d ", incl_level);
        }
        else {
           fprintf(log_file, "   ");
        }
      }
      else {
        fprintf(log_file, "%9s", "");
      }
      if(opt.verbose) {
        if(code_list->entries[i].skip || code_list->entries[i].type == t_skip) {
          fprintf(log_file, "%5s  ", "");
        }
        else {
          fprintf(log_file, "%5d  ", i);
        }
      }
      if(code_list->entries[i].size && !code_list->entries[i].no_ofs) {
        fprintf(log_file, "0x%05x  ", code_list->entries[i].ofs);
      }
      else {
        fprintf(log_file, "%*s", 9, "");
      }
      if(code_list->entries[i].type < sizeof type_name / sizeof *type_name) {
        fprintf(log_file, "%-6s", type_name[code_list->entries[i].type]);
      }
      else {
        fprintf(log_file, "<%4u>", code_list->entries[i].type);
      }
      hex_len = code_list->entries[i].enc ? code_list->entries[i].size : 0;
      if(hex_len > 8) hex_len = 8;
      for(unsigned u = 0; u < hex_len; u++) {
        fprintf(log_file, " %02x", code_list->entries[i].enc[u]);
      }
    }
    else {
      hex_len = 8;
    }

    type_t type = code_list->entries[i].type;
    if(code_list->entries[i].xref_to) type = code_list->entries[code_list->entries[i].xref_to].type;

    fprintf(log_file, "%*s", 3 * (8 - hex_len) + 2 * code_list->entries[i].indent + (full_log ? 2 : 0), "");

    if(type == t_skip || code_list->entries[i].skip) {
      fprintf(log_file, "%s", code_list->entries[i].name ?: "");
    }
    else if(
      type == t_string ||
      type == t_word ||
      type == t_ref ||
      type == t_get ||
      type == t_set
    ) {
      if(type == t_string) fprintf(log_file, "\"");
      if(type == t_ref) fprintf(log_file, "/");
      if(type == t_get) fprintf(log_file, ".");
      if(type == t_set) fprintf(log_file, "=");
      s = code_list->entries[i].value.p;
      unsigned p_len = code_list->entries[i].value.p_len;
      while(p_len--) {
        if(*s >= 0 && *s < 0x20) {
          if(*s == '\n') {
            fprintf(log_file, "\\n");
          }
          else if(*s == '\t') {
            fprintf(log_file, "\\t");
          }
          else {
            fprintf(log_file, "\\x%02x", (unsigned char) *s);
          }
        }
        else {
          fprintf(log_file, "%c", *s);
        }
        s++;
      }
      if(type == t_string) fprintf(log_file, "\"");
    }
    else {
      fprintf(log_file, "%s", code_list->entries[i].name ?: "");
    }

    if(full_log && code_list->entries[i].enc && code_list->entries[i].size > 8) {
      for(j = 8; j < (int) code_list->entries[i].size; j++) {
        if(j & 7) {
          fprintf(log_file, " ");
        }
        else {
          fprintf(log_file, "\n%*s", 25 + (opt.verbose ? 7 : 0), "");
        }
        fprintf(log_file, "%02x", code_list->entries[i].enc[j]);
      }
    }
    fprintf(log_file, "\n");
  }

  return err;
}


// Decode single instruction (from binary representation).
//
// An instruction decodes to:
//
//   - type: a 4 bit type
//
// and for scalar types:
//
//   - arg1: a 64 bit value (unsigned, except for type t_int, which is signed)
//
// alternatively, for string-like types:
//
//   - arg1: a 64 bit value (length of arg2)
//   - arg2: binary blob of length arg1
//
// Note that t_code is also string-like.
//
unsigned decode_instr(uint8_t *data, type_t *type, int64_t *arg1, uint8_t **arg2)
{
  unsigned u, len;
  type_t t;
  unsigned inst_size = 1;
  int64_t val;

  u = data[0] >> 4;
  *type = t = data[0] & 0xf;
  *arg2 = 0;

  if(TYPE_EXPECTS_DATA(t)) {
    if(u >= 12) {
      u -= 11;
      len = decode_number(data + 1, u);
      inst_size += u;
    }
    else {
      len = u;
    }
    *arg1 = len;
    // we want to decode the code blobs
    if(t != t_code) {
      *arg2 = data + inst_size;
      inst_size += len;
    }
  }
  else {
    if(u >= 8) {
      u -= 7;
      val = (int64_t) decode_number(data + 1, u);
      inst_size += u;
      if(t == t_int) {
        // expand sign bit
        val <<= 8 * (8 - u);
        val >>= 8 * (8 - u);
      }
    }
    else {
      val = u;
    }
    *arg1 = val;
  }

  return inst_size;
}


// Convert binary representation to internal code list.
//
int parse_binary(code_list_t *code_list, dict_list_t *dict_list, file_data_t *fd)
{
  unsigned i, inst_size;
  code_t *c;
  type_t type;
  int64_t arg1;
  unsigned char *arg2;

  // track indentation separately
  unsigned indent_code = 0;
  unsigned indent_array = 0;
  unsigned indent_hash = 0;

  struct {
    unsigned start_idx;
    unsigned end_ofs;
  } code_block[MAX_INDENT] = {};

  int err = 0;

  unsigned start_ofs = 0;

  if(code_list->size > 0) {
    start_ofs = code_list->entries[code_list->size - 1].ofs + code_list->entries[code_list->size - 1].size;
    // to account for magic header comment, which will be removed
    start_ofs -= 8;
  }

  for(i = 0; i < fd->size; i += inst_size) {
    inst_size = decode_instr(fd->data + i, &type, &arg1, &arg2);

    // skip first entry but check it is indeed the magic comment
    if(i == 0) {
      if(type != t_comment || arg1 != 7 || decode_number(arg2, arg1) != GFXBOOT_MAGIC) {
        err = 1;
        fprintf(stderr, "error: gfxboot magic not matching\n");

        return err;
      }

      if(opt.verbose >= 2) {
        c = new_code(code_list);
        c->type = t_skip;
        c->skip = 1;
        asprintf(&c->name, "# file %s", fd->name);
      }

      continue;
    }

    if(indent_code) {
      if(code_block[indent_code - 1].end_ofs == start_ofs + i) {
        indent_code--;
        if(
          code_list->entries[code_list->size - 1].type != t_prim ||
          code_list->entries[code_list->size - 1].value.u != prim_idx_code_end
        ) {
          c = new_code(code_list);
          c->type = t_prim;
          c->value.u = prim_idx_code_end;
          c->name = strdup("}");
          c->indent = indent_code + indent_array + indent_hash;
        }
        unsigned start_idx = code_block[indent_code].start_idx;
        code_t *c_start = code_list->entries + start_idx;
        if(c_start->type != t_code) {
          fprintf(stderr, "Internal error %d\n", __LINE__);
          exit(12);
        }
        // adjust value of t_code: code list index of first instruction after code block (== current list size)
        c_start->jmp_to = code_list->size;
      }
    }

    if(i + inst_size > fd->size) {
      err = 1;

      if(i) {
        fprintf(stderr, "error: instruction size bounds exceeded: %u > %u\n", i + inst_size, fd->size);
      }
      else {
        fprintf(stderr, "error: invalid file format\n");
      }

      return err;
    }

    c = new_code(code_list);
    c->type = type;

    if(
      i == 0 &&
      !(
        c->type == t_comment &&
        inst_size == 8
      )
    ) {
      err = 1;

      fprintf(stderr, "error: invalid file format\n");

      return err;
    }

    c->indent = indent_code + indent_array + indent_hash;
    c->ofs = start_ofs + i;
    c->size = inst_size;
    c->enc = malloc(inst_size);
    memcpy(c->enc, fd->data + i, inst_size);

    c->value.u = (uint64_t) arg1;

    if(arg2) {
      c->value.p = arg2;
      c->value.p_len = arg1;
    }

    if(c->type == t_xref) {
      c->value.u = (uint64_t) arg1;
      code_t *c_ref = NULL;
      if(arg1 > 0 && arg1 < c->ofs) {
        c_ref = find_code_by_ofs(code_list, c->ofs - arg1);
      }
      if(c_ref) c->xref_to = c_ref->idx;
      if(!c->xref_to) {
        fprintf(stderr, "error: invalid cross reference: ofs 0x%x, %d\n", c->ofs, (unsigned) arg1);
        err = 2;

        return err;
      }
      unsigned c_old_idx = c->idx;
      c = clone_code(code_list, c->xref_to);
      if(!c) {
        fprintf(stderr, "out of memory\n");
        err = 2;

        return err;
      }

      code_t *c_old = code_list->entries + c_old_idx;

      c_old->skip = 1;
      c->ofs = c_old->ofs;
      c->indent = c_old->indent;
      c->no_ofs = 1;
      c->xref_to = 0;

      asprintf(&c_old->name, "# -> ref to %u", c_old->xref_to);
    }

    switch(c->type) {
      case t_code:
        if(indent_code >= MAX_INDENT) {
          fprintf(stderr, "code indentation too large\n");
          err = 2;

          return err;
        }

        indent_code++;
        code_block[indent_code - 1].start_idx = c->idx;
        code_block[indent_code - 1].end_ofs = c->ofs + c->size + c->value.u;

        c->name = (char *) prim_names[prim_idx_code_start];
        break;

      case t_int:
        asprintf(&c->name, "%lld", (long long) arg1);
        break;

      case t_string:
      case t_word:
      case t_ref:
      case t_get:
      case t_set:
        c->name = calloc(1, c->value.p_len + 1);
        memcpy(c->name, c->value.p, c->value.p_len);
        break;

      case t_prim:
        if(arg1 < dict_list->size) {
          c->name = strdup(dict_list->entries[arg1].name);
        }
        else {
          err = 1;
          fprintf(stderr, "error: word %u not in dictionary\n", (unsigned) arg1);

          return err;
        }
        if(arg1 == prim_idx_code_end) {
          // indent out line with closing '}'
          if(c->indent) c->indent--;
          break;
        }
        break;

      case t_bool:
        asprintf(&c->name, "%s", arg1 ? "true" : "false");
        break;

      case t_nil:
        c->name = strdup("nil");
        break;

      case t_comment:
        break;

      case t_xref:
        break;

      default:
        err = 2;
        fprintf(stderr, "error: type %d not recognized\n", c->type);

        return err;
    }

    // update indentation for array and hash elements
    if(c->type == t_word || c->type == t_prim) {
      if(!strcmp(c->name, prim_names[prim_idx_array_start])) inc_indentation(&indent_array);
      if(!strcmp(c->name, prim_names[prim_idx_array_end])) dec_indentation(&indent_array, c);
      if(!strcmp(c->name, prim_names[prim_idx_hash_start])) inc_indentation(&indent_hash);
      if(!strcmp(c->name, prim_names[prim_idx_hash_end])) dec_indentation(&indent_hash, c);
    }
  }

  return 0;
}


// Increase indentation level.
void inc_indentation(unsigned *indent)
{
  (*indent)++;
}


// Decrease indentation level.
void dec_indentation(unsigned *indent, code_t *code)
{
  if(*indent) {
    (*indent)--;
    // indent out line with closing bracket
    if(code->indent) code->indent--;
  }
}
