/* 
 * Compilado en Windows 10 con msys2 - UCRT64
 * Compilar: gcc -O2 -Wall -Wextra -o chunker chunker.c -DCHUNKER_MAIN
 *            |   |    |     |                           |
 *            |   |    |     └ Warnings adicionales      └ Macro CHUNKER_MAIN
 *            |   |    └ Todos los Warnings (comunes)
 *            |   └ -O2 Optimización nivel 2.
 *            |     -O0 Sin optimizar.
 *            |     -O3 Agresivo.
 *            |     -Os Optimiza por tamaño.
 *            └ GNU Compiler Collection
 */


/******************************************
 *       DETECCIÓN DE PLATAFORMAS         *
 *              SOPORTADAS                *
 ******************************************/
#if defined(_WIN32)
  #define PLATFORM_WINDOWS 1
#elif defined(__unix__)  || defined(__unix) || \
     (defined(__APPLE__) && defined(__MACH__))
  #define PLATFORM_UNIX 1
#else
  #error "Plataforma no soportada: Windows, macOS, Android o Linux"
#endif


#define _GNU_SOURCE
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>  // Estructura de datos con información del archivo

#include "chunker.h"

#if defined(PLATFORM_WINDOWS)
#include <windows.h>
#endif

#if defined(PLATFORM_UNIX)
#include <sys/mman.h>
#include <strings.h>
#endif

static int directoryBuild(const char *dir)
{
  /* Entradas: ruta de UN solo nivel (sin separadores pendientes)
   *  Salidas: 0 si el directorio se creó o ya existía;
   *          -1 si falló por otro motivo (permisos, ruta inválida)
   */
#if defined(PLATFORM_WINDOWS)
  if (CreateDirectoryA(dir, NULL)) return 0;
  if (GetLastError() == ERROR_ALREADY_EXISTS)
  {
    DWORD a = GetFileAttributesA(dir);
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) return 0;
  }
  return -1;
#elif defined(PLATFORM_UNIX)
  if (mkdir(dir, 0755) == 0) return 0;  // 0755 = octal: dueño rwx, grupo rx, otros rx.
  if (errno == EEXIST) {
    struct stat st;
    if (stat(dir, &st) == 0 && S_ISDIR(st.st_mode)) return 0;
  }
  return -1;
#endif
}

static bool dirLevelIsValid(const char *comp)
{
  /* Entradas: un componente de ruta (texto entre separadores, sin '\0' intermedios)
   *  Salidas: true  si es sintácticamente válido en esta plataforma;
   *           false si Windows/Linux lo rechazaría o lo normalizaría de forma confusa
   */
  if (!comp || comp[0] == '\0') return true; // vacío = separador doble, OK
  if (strcmp(comp, ".") == 0 || strcmp(comp, "..") == 0) return true; // válidos, no tocar

#if defined(PLATFORM_WINDOWS)
  size_t len = strlen(comp);
  if (comp[len - 1] == '.' || comp[len - 1] == ' ')  // trailing dot/space: Windows normaliza
    return false;
  for (size_t i = 0; comp[i]; i++)
  {
    switch (comp[i])
    {
      case '<': case '>': case ':': case '"':
      case '|': case '?': case '*':            // prohibidos en Windows
      return false;
    }
  }
  /* Nombres reservados: CON, PRN, AUX, NUL, COM1..9, LPT1..9 */
  static const char *const reserved[] =
  {
    "CON","PRN","AUX","NUL",
    "COM1","COM2","COM3","COM4","COM5","COM6","COM7","COM8","COM9",
    "LPT1","LPT2","LPT3","LPT4","LPT5","LPT6","LPT7","LPT8","LPT9", NULL
  };
  for (int i = 0; reserved[i]; i++)
    if (_stricmp(comp, reserved[i]) == 0) return false;
#endif
  
  return true;  // Unix_Like: solo '/' y '\0' son inválidos, y ya están excluidos
}

static bool dirExists(const char *dir)
{
  /* Entradas: ruta a comprobar
   *  Salidas: true  si existe Y es directorio;
   *           false si no existe, es archivo regular,
   *                   o la ruta a comprobar es NULL
   */
  if (!dir) return false;
#if defined(PLATFORM_WINDOWS)
  DWORD   attrs =  GetFileAttributesA(dir);
  return (attrs != INVALID_FILE_ATTRIBUTES) &&
         (attrs &  FILE_ATTRIBUTE_DIRECTORY);
#elif defined(PLATFORM_UNIX)
  struct stat st;
  return (stat(dir, &st) == 0) && S_ISDIR(st.st_mode);
#endif
}

static bool fileExists(const char *dir)
{
  /* Entradas: ruta a comprobar
   * Salidas:  true si path existe Y es un archivo regular (no directorio);
   *           false si path es NULL, no existe, es directorio, o es otro
   *           tipo de objeto (dispositivo, socket, etc. en Unix_Like)
   */
  if (!dir || dir[0] == '\0') return false;

#if defined(PLATFORM_WINDOWS)
  DWORD   attrs =  GetFileAttributesA(dir);
  return (attrs != INVALID_FILE_ATTRIBUTES) &&
        !(attrs &  FILE_ATTRIBUTE_DIRECTORY);
#elif defined(PLATFORM_UNIX)
  struct stat st;
  return (stat(dir, &st) == 0) && S_ISREG(st.st_mode);
#endif
}

static int newDir(const char *dir)
{
  /* Entradas: ruta de directorio a crear, con o sin niveles intermedios
   *  Salidas: 0 Si el directorio existe o se creó (todos los niveles);
   *          -1 Si dir es NULL/vacío, la ruta no cabe en el búfer,
   *             o algún nivel no se puedo crear
   */
  if (!dir || dir[0] == '\0') return -1;  // NULL o cadena vacía
  
  char tmp[4096];  // Búfer temporal
  if (snprintf(tmp, sizeof tmp, "%s", dir) >= (int)sizeof tmp)
    return -1;  // Ruta demasiado larga: truncada
  
  /* Punto de inicio del recorrido: saltar '/' inicial (Unix) o "C:\" (Windows) */
  char *start = tmp;  // Puntero al arreglo del búfer temporal (búfer de trabajo)
  if (tmp[0] == '/' || tmp[0] == '\\') start = tmp + 1;
#if defined(PLATFORM_WINDOWS)
  if (tmp[1] == ':' && (tmp[2] == '\\' || tmp[2] == '/')) start = tmp + 3;
#endif

  /* Recorrido: cada separador marca el fin de un nivel */
  char *levelStart = start;
  for (char *c = start; *c; c++)
  {
    if (*c == '/' || *c == '\\' || *c == '\0')
    {
      char sep = *c;
      *c = '\0';                         // Trunca la ruta en este nivel
      if (!dirLevelIsValid(levelStart))  // Sintaxis del nivel
      { *c = sep; return -1; }           //
      if (directoryBuild(tmp) != 0)      // Crea el nivel
      { *c = sep; return -1; }           //
      if (sep == '\0') break;            //
      *c = sep;                          // Restaura el separador
      levelStart = c + 1;                // Siguiente nivel
    }
  }
  return 0;
}

static char *build_chunk_path(const char *dir, int n)
{
  /* Entradas: directorio de salida, número de chunk
   *  Salidas: cadena asignada con malloc con "dir/chunk-N.txt";
   *             NULL si dir es NULL o falla malloc
   */
  if (!dir) return NULL;
  size_t dlen = strlen(dir);
  int slash = (dlen > 0 && dir[dlen - 1] != '/');
  size_t len = dlen + (size_t)slash + 6 + 12 + 5;
  char *p = malloc(len);
  if (!p) return NULL;
  snprintf(p, len, "%s%schunk-%d.txt", dir, slash ? "/" : "", n);
  return p;
}

static int write_chunk(const char *dir, int n, const char *data, size_t size)
{
  /* Entradas: directorio, número, puntero a datos, bytes a escribir
   *  Salidas: 0 si escribió todos los bytes; -1 si falló open/write/close
   */
  char *path = build_chunk_path(dir, n);
  if (!path) return -1;

  int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  free(path);
  if (fd < 0) return -1;
  
  size_t off = 0;
  while (off < size)
  {
    ssize_t w = write(fd, data + off, size - off);
    if (w < 0)
    {
      if (errno == EINTR) continue;
      close(fd);
      return -1;
    }
    off += (size_t)w;
  }
  return (close(fd) == 0) ? 0 : -1;
}

static int split_rec(const char *data, size_t size,
                     const char *dir, size_t max_bytes, int n)
{
  /* Entradas: puntero a datos, tamaño restante, directorio,
   *             máximo por chunk, número de chunk actual
   *  Salidas: número del último chunk escrito, o -1 si falló la escritura
   */

  if (size <= max_bytes)
    return (write_chunk(dir, n, data, size) == 0) ? n : -1;
  
  size_t split = 0;
  for (size_t i = max_bytes; i > 0; i--)
  {
    if (data[i - 1] == '\n') { split = i; break; }
  }
  /* Fallback hacia delante si no hay '\n' dentro del límite */
  if (split == 0)
  {
    for (size_t i = max_bytes + 1; i < size; i++)
    {
      if (data[i - 1] == '\n') { split = i; break; }
    }
  }

  if (split == 0 || split >= size)
    return (write_chunk(dir, n, data, size) == 0) ? n : -1;

  size_t wlen = split;
  if (split > 1 && data[split - 1] == '\n')
    wlen = split - 1;

  if (write_chunk(dir, n, data, wlen) != 0) return -1;
  
  return split_rec(data + split, size - split, dir, max_bytes, n + 1);
}

int split_file(const char *input_file, const char *output_dir, size_t max_bytes)
{
  /* Entradas: ruta del archivo de entrada, directorio de salida,
   *             tamaño máximo en bytes por chunk
   *  Salidas: 0 en éxito; -1 si argumentos inválidos, falla open/fstat,
   *             falla mmap/malloc, o falla split_rec
   */
  if (!input_file || !output_dir || max_bytes == 0) return -1;

    int fd = open(input_file, O_RDONLY);
    if (fd < 0) return -1;

    struct stat st;
    if (fstat(fd, &st) != 0) { close(fd); return -1; }

    if (st.st_size == 0) {
        close(fd);
        return (write_chunk(output_dir, 1, "", 0) == 0) ? 0 : -1;
    }

#if defined(PLATFORM_WINDOWS)
  fprintf(stderr, "Usando read/malloc (fallback)\n\n");
  char *buf = malloc((size_t)st.st_size);
  if (!buf) { close(fd); return -1; }
  size_t off = 0;
  while (off < (size_t)st.st_size)
  {
    ssize_t r = read(fd, buf + off, (size_t)st.st_size - off);
    if (r <= 0)
    {
      if (r < 0 && errno == EINTR) continue;
      free(buf); close(fd); return -1;
    }
    off += (size_t)r;
  }
  close(fd);
  int rc = split_rec(buf, (size_t)st.st_size, output_dir, max_bytes, 1);
  free(buf);
  return (rc >= 0) ? 0 : -1;

#elif defined(PLATFORM_UNIX)
  fprintf(stderr, "Usando mmap (happy path)\n\n");
  void *map = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
  close(fd);
  if (map == MAP_FAILED) return -1;
  int r = split_rec((const char *)map, (size_t)st.st_size,
                     output_dir, max_bytes, 1);
  munmap(map, (size_t)st.st_size);
  return (r >= 0) ? 0 : -1;
#endif
}

#ifdef CHUNKER_MAIN
int main(int argc, char **argv)
{
  if (argc != 4)
  {
    fprintf(stderr, "uso: %s <input_file> <output_dir> <max_bytes>\n", argv[0]);
    return 1;
  } else if (!fileExists(argv[1]))
  {
    fprintf(stderr, "\n\n%s No Existe o No es un Archivo Regular\nRevise que est\u00e9 bien escrito.\n\n", argv[1]);
    return 1;
  } else if (!dirExists(argv[2]))
  {
    if (newDir(argv[2]) == -1)
    {
      fprintf(stderr, "\n\n%s No es V\u00e1lido.\nRevise que est\u00e9 bien escrito.\n\n", argv[2]);
      return 1;
    } else { fprintf(stdout, "\nDirectorio creado: %s.\n\n", argv[2]); }
  }
  
  size_t mb = (size_t)strtoull(argv[3], NULL, 10);
  return split_file(argv[1], argv[2], mb) == 0 ? 0 : 1;
}
#endif
