# third_party

- `scintilla/`：Scintilla 5.6.9に、下の差分を当てたもの。使用条件は `scintilla/License.txt`。
- `scintilla-chamemoleon.patch`：Chamemoleon用の改造の差分。行の途中でも止まれる滑らかなスクロール、箇条書きの記号に合わせた折り返し、BIZ UDゴシックで消えかける横線の描き足し。

差分は、もう当ててある。ビルドの前にすることはない。

## Scintillaを新しくするとき

`scintilla/` を新しい版に入れ替え、差分が触るファイルの改行をLFにしてから、リポジトリのルートで次を実行する。`scintilla/` の中で実行すると、何も言わずに何も変わらない。

```
git apply --directory=third_party/scintilla third_party/scintilla-chamemoleon.patch
```

今の改造を外して元の5.6.9に戻すときは、`-R` を付ける。
