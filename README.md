<p align="center"><img src="quadra-wordmark-v4-1.png" alt="Quadra" width="720"></p>

Quadra is a knowledge graph server. It runs as one C binary, stores RDF in Postgres, and checks every change against an ontology pinned to a Git tag. It provides access through SPARQL, HTTP, MCP and a web UI.

- Quadra streams Turtle, N-Triples, N-Quads and TriG into Postgres. Each load creates one version. Quadra validates the load with SHACL and rolls it back if validation finds violations.
- You can dry-run a new ontology tag against the data before applying it.
- Quadra translates SPARQL 1.1 queries and updates to SQL. You can query the data as of any past time within the graphs you have permission to read. Quadra federates queries across servers using SERVICE and a shared catalog.
- Search term labels and definitions. Use vector similarity and nearest-neighbour search (pgvector HNSW) by node, text or query vector. Quadra generates embeddings locally through llama.cpp or loads them from files.
- Change sets support review, approval rules, amendment, withdrawal and reversion. Each term has history, comments and an impact view. Quadra audits writes.
- Quadra supports users, roles, groups, sessions and API tokens. You can disable sign-in.
- The MCP server provides access to search, queries, change sets and comments within the caller’s role permissions.
- The web UI includes a SPARQL workbench, term browser, graph view, change sets and user administration.
- Tag source code with ontology terms and link it to the graph.

Run `quadra --help` for commands.
