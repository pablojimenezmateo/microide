# Handbook Index

Purpose: map the durable guidance for working in the `microide` codebase.

Use `../AGENTS.md` for repo policy and `../dev-docs/` for developer documentation. The top-level `docs/` directory is reserved for the public [GitHub Pages](https://pablojimenezmateo.github.io/microide/) site. Use this handbook to keep implementation and refactor work aligned with the product's native desktop architecture.

## Start Here

- `architecture.md`: subsystem map, ownership boundaries, and integration philosophy
- `host-services.md`: rules for project, platform, plugin, and external-tool services
- `ui-shell.md`: shell composition, event routing, redraw, and presentation guidance
- `android-ui.md`: the Android app's design system: colour roles, type roles, size tokens, the control catalogue, its rules and checks
- `cpp.md`: modern C++ ownership, interfaces, and implementation rules
- `plugins.md`: plugin contribution model and host-extension policy
- `performance.md`: tracing, profiling, and benchmark expectations
- `testing.md`: regression strategy and test execution
- `delivery.md`: commit and documentation conventions

## Supporting Docs

- `glossary.md`: canonical `microide` terminology
- `adr/`: durable architecture decisions
- `tech-debt/`: structural shortcuts and deferred cleanup worth preserving
- `product-debt/`: deferred user-facing capabilities worth preserving
- `generated/README.md`: rules for checked-in generated and reference artifacts
