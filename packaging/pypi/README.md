# cx-bin

`cx` is a package manager and build tool for C and C++, in the style of Cargo
and uv: a `cx.toml` describes a project, and `cx build`, `cx run` and
`cx test` build, run and test it, with dependencies resolved and locked.

This package installs the `cx` and `cx-registry` programs of a cx release,
unchanged, for any platform with Python:

```sh
uv tool install cx-bin
pipx install cx-bin
```

Update cx the same way (`uv tool upgrade cx-bin`); `cx self update` leaves
installs from PyPI to pip. The documentation is
[The cx Book](https://akj7.github.io/cortex/); the source is at
[github.com/AKJ7/cortex](https://github.com/AKJ7/cortex).
