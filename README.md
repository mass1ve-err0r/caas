# CAAS: COBOL as a Service
> Pure C++ 20 FaaS platform specialized for COBOL

CAAS is a lightweight, self-hosted runtime for exposing native COBOL programs as HTTP APIs, designed for enterprise environments and legacy system integration.


> [!NOTE]
> This is the backend only.<br>
> The frontend / management UI can be found [HERE](https://github.com/mass1ve-err0r/caas-frontend)


## Features

- Native COBOL execution through persistent fork servers.
- Per-function resource management using Linux cgroups v2.
- Function-level authentication and access control.
- On-demand function loading and maintenance controls.
- Web-based management interface with runtime monitoring.
- Persistent configuration using SQLite.


## Technology
- C++20
- Drogon
- GnuCOBOL
- SQLite

Primarily targeted for Linux platforms, with native macOS development support


## Licensing

CAAS is distributed in source-only form. Please refer to the [LICENSE](LICENSE.md) for the full licensing terms.

Commercial licenses, including build and deployment instructions, are available upon request.

For purchasing a commercial license or other licensing inquiries, please contact licensing@saadat.dev.

---

Copyright © 2026 Saadat Baig. All rights reserved.
