# OBJ ビュアー `objview`

`/bin/objview`（`foundation/bin/objview.c`）は Wavefront OBJ を libgl の物理ベースレンダリングで表示します（`-g`／`-f` は `/dev/vpu` の固定の照明）。読み込みは WAL `obj`（libobj）、テクスチャ画像は WAL `stb` の stb_image を使います。オプション、キー操作、制限は [シェル仕様 §10.3](../../doc/spec_Foundation_shell.md) を参照してください。

サンプルを作り、ディスクに入れて起動します（リポジトリのルートで）。

```
python examples/foundation-objview/make_sample.py target/objview-sample
python foundation/run.py --root target/objview-sample
```

シェルで実行します。

```
objview /crate.obj
objview -h -s -f /torus.obj
objview /plates.obj
```

検証は `python -m unittest discover -s foundation/tests/objview -v`（`FND_MM=nommu` でも）。
