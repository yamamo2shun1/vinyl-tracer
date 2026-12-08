# test9 2.847 秒診断ビルド：ビルドと採取の手順

対象：比較版 `8f8e65e` の音声処理をそのままに、診断採取だけを追加した検証ビルド（ブランチ `vt-diag-2847`、バージョン 0.8.3、プラグイン名 **Vinyl Tracer Diag**）。

目的：既存の test9 入力 WAV を Live で一度再生し、タイムコード入力・VST 直後の出力・素材の読み出し位置・quality・適用後の `qualityGain_`（ついでに `vinylGain_`／`muteGain_`／速度）を同じサンプル位置で採取すること。新しい PHONO テイクは不要です。

## 1. ビルド（Windows）

```bat
git fetch origin
git checkout vt-diag-2847
cmake -S . -B build-diag -DCMAKE_BUILD_TYPE=Release
cmake --build build-diag --config Release
```

生成された VST3（`VinylTracer.vst3`、プラグイン名は "Vinyl Tracer Diag"）を、通常の VST3 フォルダ（`C:\Program Files\Common Files\VST3`）へコピーしてください。Live のプラグイン一覧で **Vinyl Tracer Diag / v0.8.3** と表示されれば正しいビルドです（通常版 Vinyl Tracer と併存できます）。

## 2. Live での採取

1. プロジェクトのサンプルレートは元のテイクと同じ **48 kHz**。バッファサイズは元のテイクと同じ値にしてください（分からなければ 512 で固定し、その値を記録してください）。
2. オーディオトラックに `test9-timecode-phono-tmk2.wav` を配置し、**Warp はオフ**。
3. そのトラックに **Vinyl Tracer Diag** を挿入し、素材として元のテイクと同じ **boo-ha.wav** を読み込み、キューは元のテイクと同じ位置に合わせてください。
4. プラグインの設定は元のテイクにそろえてください（Timecode = Traktor MK2 Side B、Mode = Absolute／Relative、RPM、Gain、Loop）。**使った値を下の記録欄に書いてください。**
5. WAV を先頭から最後まで**一度だけ再生**してください。再生前にプラグインを入れた直後か、しばらく再生していたかなど、録音前の再生状態も記録してください。
6. （任意）VST 直後の出力を別トラックに録音しておくと、診断ファイルとの突き合わせに使えます。

再生が始まると、診断ファイルが自動で書かれます。保存は音声スレッドの外で行われるので、再生への影響はありません。

## 3. 成果物の場所

再生ごとに、次の2ファイルが作られます。

- `ドキュメント\VinylTracerDiag\diag-<日時>.vtdiag`（採取データ本体）
- `ドキュメント\VinylTracerDiag\diag-<日時>.txt`（設定スナップショット）

再生が終わったら、**両ファイルをそのまま送ってください**。あわせて下の記録欄もお願いします。

## 4. 記録欄

| 項目 | 値 |
| --- | --- |
| バッファサイズ | |
| Mode（Absolute / Relative） | |
| RPM | |
| Gain (dB) | |
| Loop（on / off） | |
| キューの位置（素材の何秒付近か） | |
| 録音前の再生状態（挿入直後 / 再生していた 等） | |
| 聴感で音切れが聞こえたか | |

## 5. 採取される値（参考）

1サンプルごとに、フレーム番号（開始からの通し番号）と次を記録します。

- タイムコード入力 L/R、VST 出力 L/R
- デコーダの速度・quality
- プレイヤーが適用した `qualityGain_`・`vinylGain_`・`muteGain_`
- 素材の読み出し位置（秒。スルー時や素材なしでは -1）

解析は `tools/parse_vtdiag.py` で CSV 化できます（`--window 2.80 2.90` で 1 ms 単位の表も出ます）。
