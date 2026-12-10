<!--
Copyright 2026 Ocenasek Labs, s.r.o.
SPDX-License-Identifier: Apache-2.0
-->

# Contributing

Thanks for your interest in asio-full-mcp. Issues and pull requests are welcome.

## Pull requests

- One topic per pull request, branched from `main`.
- CI must pass: Linux build and tests (incl. AddressSanitizer/UBSan), the
  installed-package and FetchContent consumer builds, the MCP conformance
  suite, and the macOS and Windows builds.
- Bug fixes come with a regression test. New behaviour comes with tests and,
  where users see it, a README update.
- New source files start with the two-line header used everywhere else:

  ```cpp
  // Copyright 2026 Ocenasek Labs, s.r.o.
  // SPDX-License-Identifier: Apache-2.0
  ```

## Licence

The project is licensed under the [Apache License 2.0](LICENSE). By submitting a
contribution you agree that it is licensed under the same terms (Apache-2.0,
section 5).

## How changes are made here

Some changes in this repository are prepared by an AI assistant working under
its own GitHub account. Every such change goes through a pull request and is
reviewed and merged by the maintainer, like any other contribution.
