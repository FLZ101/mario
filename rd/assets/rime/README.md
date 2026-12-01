# Mario Rime Pinyin Data

This offline package contains the raw Simplified Pinyin schema, dictionary,
and preset configuration used by the Mario Rime adapter. At first startup,
the already-linked Mario `librime` deploy API compiles the schema, prism, and
dictionary table into the writable per-user Rime directory. Generated files
are not included in the boot image.

The schema and dictionary come from `rime-pinyin-simp` revision
`52b9c75f085479799553f2499c4f4c611d618cdf`. The dictionary is derived from
Android Pinyin IME data. The preset configuration comes from `rime-prelude`
revision `dd84abecc33f0b05469f1d744e32d2b60b3529e3`. `SHA256SUMS` verifies all
packaged runtime inputs. See `licenses/` for the notices for the data, Rime
runtime, and its statically linked dependencies.

## Runtime Generation

The WM calls librime's deployment API when the per-user compiled schema or
dictionary is missing. Rime writes the result under
`$HOME/.config/mario/rime/build`; subsequent startups reuse it. This reuses the
target librime already linked into Mario and does not build a second Rime or
ship a host-native deployer.

The runtime package includes only the raw inputs and configuration needed for
offline deployment. Verify those files with:

```sh
cd /usr/share/mario/rime && sha256sum -c SHA256SUMS
```
