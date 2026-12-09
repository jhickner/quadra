#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
  if (argc < 2) {
    fputs("usage: embed OUT.c NAME=PATH...\n", stderr);
    return 2;
  }
  FILE *o = fopen(argv[1], "w");
  if (!o) return 1;
  fputs("#include \"assets.h\"\n\n", o);
  for (int i = 2; i < argc; i++) {
    const char *eq = strchr(argv[i], '=');
    if (!eq) return 2;
    FILE *f = fopen(eq + 1, "rb");
    if (!f) {
      fprintf(stderr, "embed: cannot open %s\n", eq + 1);
      return 1;
    }
    fprintf(o, "static const unsigned char a%d[] = {", i);
    int c, n = 0;
    while ((c = fgetc(f)) != EOF) {
      fprintf(o, "%s%d", n == 0 ? "\n" : n % 32 ? "," : ",\n", c);
      n++;
    }
    fprintf(o, "%s0};\n", n ? "," : "");
    fclose(f);
    fprintf(o, "#define L%d %d\n", i, n);
  }
  fputs("\nconst quadra_asset quadra_assets[] = {\n", o);
  for (int i = 2; i < argc; i++) {
    const char *eq = strchr(argv[i], '=');
    fprintf(o, "  {\"%.*s\", a%d, L%d},\n", (int)(eq - argv[i]), argv[i], i, i);
  }
  fputs("  {0, 0, 0}};\n", o);
  return fclose(o) ? 1 : 0;
}
