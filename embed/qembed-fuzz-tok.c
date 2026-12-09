#include "qembed.c"

static qembed *tok_handle(void) {
    static qembed *e;
    if (e) return e;
    const char *path = getenv("QEMBED_FUZZ_MODEL");
    e = calloc(1, sizeof *e);
    if (!path || !e) abort();
    llama_log_set(log_none, NULL);
    llama_backend_init();
    struct llama_model_params mp = llama_model_default_params();
    mp.vocab_only = true;
    e->model = llama_model_load_from_file(path, mp);
    if (!e->model) abort();
    e->vocab = llama_model_get_vocab(e->model);
    e->keep_last = llama_vocab_get_add_sep(e->vocab) || llama_vocab_get_add_eos(e->vocab);
    e->n_max = 2048;
    e->prefix[QEMBED_DOCUMENT] = dup0("search_document: ");
    e->prefix[QEMBED_QUERY] = dup0("search_query: ");
    e->prefix[QEMBED_RAW] = dup0("");
    return e;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size > 65536) return 0;
    qembed *e = tok_handle();
    char *text = malloc(size + 1);
    if (!text) abort();
    memcpy(text, data, size);
    text[size] = 0;
    enum qembed_task task = size ? (enum qembed_task)(data[0] % 3) : QEMBED_DOCUMENT;
    int n = tokenize(e, e->prefix[task], text);
    if (n < 0 || n > e->n_max) abort();
    int nv = llama_vocab_n_tokens(e->vocab);
    for (int i = 0; i < n; i++)
        if (e->tok[i] < 0 || e->tok[i] >= nv) abort();
    if (n == e->n_max && e->keep_last && e->tok[n - 1] != llama_vocab_sep(e->vocab) && e->tok[n - 1] != llama_vocab_eos(e->vocab)) abort();
    size_t cap = (size_t)n * 64 + 64;
    char *back = malloc(cap);
    if (!back) abort();
    int m = llama_detokenize(e->vocab, e->tok, n, back, (int32_t)cap, false, false);
    if (m < 0) {
        cap = (size_t)-m + 1;
        free(back);
        back = malloc(cap);
        if (!back) abort();
        m = llama_detokenize(e->vocab, e->tok, n, back, (int32_t)cap, false, false);
    }
    if (m < 0 || (size_t)m > cap) abort();
    char piece[256];
    for (int i = 0; i < n; i++)
        if (llama_token_to_piece(e->vocab, e->tok[i], piece, (int32_t)sizeof piece, 0, true) < -(int)sizeof piece) abort();
    free(back);
    free(text);
    return 0;
}
