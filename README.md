<p align="center"><img src="quadra-wordmark-v4-1.png" alt="Quadra" width="720"></p>

Quadra is a knowledge graph server.

- Runs as a single C binary
- Pins the ontology to a Git tag
- Loads Turtle, N-Triples, N-Quads and TriG and supports streaming bulk loads
- Checks every load with SHACL and rolls back failed loads
- Runs SPARQL 1.1 queries and updates and passes 1,089 W3C tests
- Queries any past state
- Federates across servers with SERVICE
- Dry-runs ontology upgrades against live data
- Supports Postgres now, with SQLite and MySQL planned next
- Runs GPU vector search with llama.cpp (Metal and Vulkan) and pgvector halfvec and chunks data automatically
- Supports change sets with approval rules, rollback and term history
- Runs an MCP server with access scoped by role

Run `quadra --help` for commands.
