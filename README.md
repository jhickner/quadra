<p align="center"><img src="quadra-wordmark-v4-1.png" alt="Quadra" width="720"></p>

Quadra is a knowledge graph server written in C. It stores RDF in Postgres and validates every change against an ontology pinned to a Git tag.

- Load Turtle, N-Triples, N-Quads and TriG. Quadra rolls back loads that fail SHACL validation.
- Query and update with SPARQL 1.1. Quadra supports queries at past points in time and SERVICE federation across Quadra servers.
- Dry-run a new ontology tag against existing data before switching to it.
- Search terms by label, definition or vector similarity using pgvector for vector search. Embeddings come from llama.cpp or files.
- Propose edits as change sets with review, approval rules and rollback. Quadra retains each term's history and comments.
- Control access with users, roles, groups and API tokens.
- Connect agents through the MCP server. Access is limited to the caller's role.
- Use the web UI for the SPARQL workbench, term browser, graph view, change sets and user administration.
- Link source code to ontology terms.

Run `quadra --help` for commands.
