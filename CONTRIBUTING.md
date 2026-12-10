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
- Every source file starts with a copyright line and the SPDX licence
  identifier. A new file carries the copyright of its author, e.g.:

  ```cpp
  // Copyright 2026 Jane Doe
  // SPDX-License-Identifier: Apache-2.0
  ```

  When you substantially change an existing file, you may add your own
  copyright line below the existing ones. Never remove or change someone
  else's copyright line.

## Licence and copyright

The project is licensed under the [Apache License 2.0](LICENSE). You keep the
copyright of your contributions; by submitting a contribution you license it
under the same terms (Apache-2.0, section 5). There is no contributor licence
agreement (CLA).

### Developer Certificate of Origin (optional)

You may sign off your commits (`git commit -s`), which adds a line

```
Signed-off-by: Jane Doe <jane@example.com>
```

By signing off you certify the [Developer Certificate of Origin 1.1](https://developercertificate.org/):
that you wrote the change or otherwise have the right to submit it under the
project's licence. Sign-off is welcome but not required.

## How changes are made here

Some changes in this repository are prepared by an AI assistant working under
its own GitHub account. Every such change goes through a pull request and is
reviewed and merged by the maintainer, like any other contribution. These
changes are made on behalf of Ocenasek Labs, s.r.o. and carry its copyright.
