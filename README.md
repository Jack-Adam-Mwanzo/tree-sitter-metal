# Tree-sitter Metal Shading Language

A [Tree-sitter](https://tree-sitter.github.io/tree-sitter/) grammar for **Metal Shading Language (MSL)**.

This project is a fork of [tree-sitter-cpp](https://github.com/tree-sitter/tree-sitter-cpp) to support parsing Metal Shading Language while adding MSL-specific syntax such as address spaces, shader function qualifiers, Metal attributes, built-in types, and other Metal-specific constructs.

## Status

**Parser: v1**

The grammar has been benchmarked against a large corpus of real-world `.metal` files.

| Metric | Result |
|---|---:|
| Files discovered | 11,036 |
| Files analyzed | 6,049 |
| Grammar success rate | **100.00%** |
| Files requiring grammar patches | **0** |
| Tool failures | **0** |
| Files rejected by the Metal compiler | 3,892 |

The analyzed corpus contains 6,049 files that passed the benchmark's compiler-based filtering process.

The parser also successfully processed 3,753 of the 3,892 files rejected by the Metal compiler.

> The 100% result means that no grammar gaps were detected in the analyzed corpus. It does not claim that every possible MSL construct has been formally verified.

## Contributing

Contributions, bug reports, grammar improvements, and real-world MSL examples are welcome.

If you find a Metal construct that does not parse correctly, please provide:

1. The smallest MSL example that reproduces the problem.
2. The generated Tree-sitter syntax tree.
3. The expected structure, if known.
4. The Metal compiler behavior, if relevant.

Real-world `.metal` examples are particularly useful for improving grammar coverage.

## License

This project is derived from `tree-sitter-cpp`.

See the repository's license files for licensing information and the applicable upstream license.