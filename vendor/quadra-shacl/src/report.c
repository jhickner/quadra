static void json_str(sbuf *b, const char *s, size_t n) {
  sb_putc(b, '"');
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)s[i];
    if (c == '"' || c == '\\') {
      sb_putc(b, '\\');
      sb_putc(b, (char)c);
    } else if (c == '\n') sb_put(b, "\\n");
    else if (c == '\r') sb_put(b, "\\r");
    else if (c == '\t') sb_put(b, "\\t");
    else if (c < 0x20) sb_printf(b, "\\u%04x", c);
    else sb_putc(b, (char)c);
  }
  sb_putc(b, '"');
}

static void json_term(sbuf *b, const char *nt) {
  if (!nt) {
    sb_put(b, "null");
    return;
  }
  size_t n = strlen(nt);
  if (nt[0] == '<' && n >= 2) {
    sb_put(b, "{\"type\": \"uri\", \"value\": ");
    json_str(b, nt + 1, n - 2);
    sb_putc(b, '}');
    return;
  }
  if (nt[0] == '_' && n >= 2) {
    sb_put(b, "{\"type\": \"bnode\", \"value\": ");
    json_str(b, nt + 2, n - 2);
    sb_putc(b, '}');
    return;
  }
  sbuf lex = {0};
  const char *p = nt + 1;
  for (; *p && *p != '"'; p++) {
    if (*p == '\\' && p[1]) {
      p++;
      sb_putc(&lex, *p == 'n' ? '\n' : *p == 't' ? '\t' : *p == 'r' ? '\r' : *p);
    } else sb_putc(&lex, *p);
  }
  sb_put(b, "{\"type\": \"literal\", \"value\": ");
  json_str(b, lex.p ? lex.p : "", lex.n);
  sb_free(&lex);
  if (*p == '"') p++;
  if (*p == '@') {
    sb_put(b, ", \"xml:lang\": ");
    json_str(b, p + 1, strlen(p + 1));
  } else if (p[0] == '^' && p[1] == '^' && p[2] == '<' && strlen(p) > 3) {
    sb_put(b, ", \"datatype\": ");
    json_str(b, p + 3, strlen(p + 3) - 1);
  }
  sb_putc(b, '}');
}

static char *to_arena(sbuf *b, qshacl_alloc_fn alloc, void *arena) {
  char *r = alloc(arena, b->n + 1);
  if (r) memcpy(r, b->p ? b->p : "", b->n + 1);
  sb_free(b);
  return r;
}

char *qshacl_report_json(const qshacl_report *r, qshacl_alloc_fn alloc, void *arena) {
  sbuf b = {0};
  sb_printf(&b, "{\"conforms\": %s, \"truncated\": %s, \"count\": %d, \"results\": [", r->conforms ? "true" : "false",
            r->truncated ? "true" : "false", r->n);
  for (int i = 0; i < r->n; i++) {
    const qshacl_result *x = &r->results[i];
    sb_put(&b, i ? ",\n  {" : "\n  {");
    sb_put(&b, "\"focusNode\": ");
    json_term(&b, x->focus);
    sb_put(&b, ", \"resultPath\": ");
    if (x->path) json_str(&b, x->path, strlen(x->path));
    else sb_put(&b, "null");
    sb_put(&b, ", \"value\": ");
    json_term(&b, x->value);
    sb_put(&b, ", \"sourceShape\": ");
    json_term(&b, x->shape);
    sb_put(&b, ", \"sourceConstraintComponent\": ");
    json_term(&b, x->component);
    sb_put(&b, ", \"resultSeverity\": ");
    json_term(&b, x->severity);
    if (x->constraint) {
      sb_put(&b, ", \"sourceConstraint\": ");
      json_term(&b, x->constraint);
    }
    sb_put(&b, ", \"resultMessage\": [");
    for (int j = 0; j < x->nmessages; j++) {
      if (j) sb_put(&b, ", ");
      json_term(&b, x->messages[j]);
    }
    sb_put(&b, "]}");
  }
  sb_put(&b, r->n ? "\n]}\n" : "]}\n");
  return to_arena(&b, alloc, arena);
}

char *qshacl_report_turtle(const qshacl_report *r, qshacl_alloc_fn alloc, void *arena) {
  sbuf b = {0};
  sb_put(&b, "@prefix sh: <" NS_SH "> .\n\n[] a sh:ValidationReport ;\n  sh:conforms ");
  sb_put(&b, r->conforms ? "true" : "false");
  for (int i = 0; i < r->n; i++) {
    const qshacl_result *x = &r->results[i];
    sb_put(&b, i ? " , [\n" : " ;\n  sh:result [\n");
    sb_printf(&b, "    a sh:ValidationResult ;\n    sh:focusNode %s ;\n", x->focus);
    if (x->path_ttl) sb_printf(&b, "    sh:resultPath %s ;\n", x->path_ttl);
    if (x->value) sb_printf(&b, "    sh:value %s ;\n", x->value);
    for (int j = 0; j < x->nmessages; j++) sb_printf(&b, "    sh:resultMessage %s ;\n", x->messages[j]);
    if (x->constraint) sb_printf(&b, "    sh:sourceConstraint %s ;\n", x->constraint);
    sb_printf(&b, "    sh:sourceShape %s ;\n    sh:sourceConstraintComponent %s ;\n    sh:resultSeverity %s\n  ]", x->shape,
              x->component, x->severity);
  }
  sb_put(&b, " .\n");
  return to_arena(&b, alloc, arena);
}
