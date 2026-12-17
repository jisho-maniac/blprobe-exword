# SH7724 INTC レジスタ確認メモ（BLProbe第2段階）

2026-12-17作成。実機XD-A4800で減光割り込みの優先度が8と確定し、
蓋閉じ消灯はIMASK=8でも復活しなかったため、優先度8の割り込み
発生源を特定するためにINTC優先度レジスタを読む。

## 出典

- SH7724 User's Manual: Hardware Rev.1.00 (May 2010), Section 13
  Interrupt Controller (INTC), Table 13.2 Register Configuration
  (p.299-300), 13.3.3 INTPRI00 (p.306), 13.3.4 IPRA-IPRL と
  Table 13.4 (p.307-308), 13.3.5 INTREQ00 (p.309-311),
  13.3.6 INTMSK00 (p.312), 13.3.8 IMR0-12 と Table 13.5 (p.314-316),
  13.3.10 USERIMASK (p.317), 13.3.11 NMIFCR (p.318)
  https://github.com/tahamsaglam/w0807/raw/0b88cb2c2056006c504cc5dfb89ba3181314a4fa/SH7724%20hardware%20manual%20Rev1.0_En.pdf
  公式配布ページ: https://www.renesas.com/en/document/mat/sh7724-users-manual-hardware
- 裏付け（Linuxカーネル sh7724 R-standby save/restore、
  IPRA-IPRL = 0xa4080000 + 4*n、IMR0 = 0xa4080080）:
  https://git.congatec.com/arm-nxp/imx6-family/kernel-imx6-family/-/commit/da14909eb0749c2788fc704be6dbdebb620602f6

## 確証できたレジスタ（Table 13.2）

| レジスタ | アドレス | アクセス | サイズ |
|---|---|---|---|
| ICR0 | 0xA4140000 | R/W | 16 |
| INTPRI00 | 0xA4140010 | R/W | 32 |
| ICR1 | 0xA414001C | R/W | 16 |
| INTREQ00 | 0xA4140024 | R/W | 8 |
| INTMSK00 | 0xA4140044 | R/W | 8 |
| INTMSKCLR00 | 0xA4140064 | Wのみ | 8 |
| NMIFCR | 0xA41400C0 | R/W | 16 |
| USERIMSK | 0xA4700000 | R/W | 32 |
| IPRA〜IPRL | 0xA4080000 + 4*n (n=0..11) | R/W | 16 |
| IMR0〜IMR12 | 0xA4080080 + 4*n (n=0..12) | R/W | 8 |
| IMCR0〜IMCR12 | 0xA40800C0 + 4*n | Wのみ | 8 |

## 優先度フィールド配置（確証済み、デコード可）

- INTPRI00: 4ビット×8。bit31-28=IRQ0、27-24=IRQ1、23-20=IRQ2、
  19-16=IRQ3、15-12=IRQ4、11-8=IRQ5、7-4=IRQ6、3-0=IRQ7。
  値0はマスク要求、15が最高。
- IPRA〜IPRL: 4ビット×4（IPR0n=bit15-12、IPR1n=11-8、IPR2n=7-4、
  IPR3n=3-0）。発生源はTable 13.4:
  - IPRA: TMU0_0 / TMU0_1 / TMU0_2 / IrDA
  - IPRB: JPU / LCDC / DMAC1A / BEU2_1
  - IPRC: TMU1_0 / TMU1_1 / TMU1_2 / SPU
  - IPRD: (予約) / MMCIF / (予約) / ATAPI
  - IPRE: DMAC0A / CEU2_0・BEU2_0・VEU3F1・VOU2 / SCIFA3 / VPU5F
  - IPRF: KEYSC / DMAC0B / USB0・USB1 / CMT
  - IPRG: SCIF0 / SCIF1 / SCIF2 / VEU3F0
  - IPRH: MSIOF0 / MSIOF1 / I2C1 / I2C0
  - IPRI: SCIFA4 / ICB / TSIF / 2DG・ICB
  - IPRJ: CEU2_1 / EtherMAC / FSI / SDHI1
  - IPRK: RTC / DMAC1B / ICB / SDHI0
  - IPRL: SCIFA5 / (予約) / TPU / 2DDMAC
  予約フィールドは不定値が読めるため、優先度8判定では名前を「-」とし、
  候補として数えても実在の発生源とは限らない点に注意。

## 読み取り副作用の確認

- 上記R/Wレジスタはいずれも読み取りでクリアされる仕様ではない。
  INTREQ00のクリアは「1を読んだ後に0を書く」操作で、読み取り
  自体は状態を変えない（13.3.5）。NMIFCRのNMIFLも書き込み0で
  クリアされ、読み取りでは消えない（13.3.11）。
- IMCR0〜12とINTMSKCLR00は書き込み専用で、読み取り値は不定
  （13.3.7、13.3.9）。BLProbeでは読まない・書かない。
- USERIMSKは書き込み時にbit31-24へ0xA5が必要な保護付き。
  読み取りは通常レジスタとして可（13.3.10）。アドレスだけ
  0xA4700000と別ページのため、読み取りはマスク系一括読みの
  中に含め、マーカー画面で切り分けられる形にした。

## BLProbe第2段階での読み方

- F4 1回目: READING INTC PRIO... 表示後にINTPRI00とIPRA〜IPRLを
  読み、生値と「優先度8の発生源一覧」を表示。
- F4 2回目: READING INTC MASKS... 表示後にICR0/1、INTREQ00、
  INTMSK00、NMIFCR、USERIMSK、IMR0〜12を読み生値表示。
  IMRのビット対応はTable 13.5（bit=1でマスク中）。
- 書き込みは一切なし。次段で発生源だけをマスクする場合は
  IMR（周辺）/ INTMSK00（IRQピン）への1書き込みと、
  IMCR / INTMSKCLR00による復帰が候補になる。

## 第3段階: RTC割り込みのIMR/IMCRビット確認（2026-12-17）

出典は上記SH7724 User's Manual: Hardware Rev.1.00 Section 13。
13.3.8（p.314）、13.3.9（p.315）、Table 13.5（p.316）で確認した。

- RTC割り込みは3本ある。IMR10/IMCR10（IMR10=0xA40800A8、
  IMCR10=0xA40800E8）の bit2=ATI（アラーム）、bit1=PRI（周期）、
  bit0=CUI（桁上がり）。bit7は予約、bit6=DADERR、bit5=DEI5、
  bit4は予約、bit3=DEI4（DMAC1B）。
- 実機XD-A4800のIMR10=0x15（0001_0101）では、ATI（bit2）と
  CUI（bit0）がマスク済み、PRI（bit1）だけが有効。bit4の1は
  予約ビットの不定読み値。したがって優先度8で実際に動いている
  RTC割り込みはPRIであり、第3段階の対象はIMR10 bit1のみ。
- マスク方法: IMR10へ0x02を書く（13.3.8: 1を書いたビットだけ
  マスクされ、0を書いたビットは影響を受けない。予約ビットへは
  0を書くことになっているため、他ビットは全て0で書く）。
- 解除方法: IMCR10へ0x02を書く（13.3.9: 1を書いたビットの
  マスクが解除され、0は無視される。IMCRは書き込み専用で
  読み取り値は不定なので読まない。解除確認はIMR10の読み戻しで
  bit1=0を見る）。
- PRIはRTCの周期割り込み（Section 28、RCR2のPESで周期設定、
  PEFが立つ）。マスクしてもRTCの時刻カウンタ自体は止まらない。
  libsh4aのrtc_get_timeは0xA413FEC2〜の時刻レジスタを直接読む
  （逆アセンブル確認済み）ため、PRIマスク中もカウントダウンの
  時刻読み取りは影響を受けないはず。ただしマスク中はPEFが
  立ったまま残る可能性があり、解除直後に周期割り込みが1回
  入ることがある。
- 第3段階の書き込みはIMR10/IMCR10への0x02のみ。他レジスタは
  書かない。テスト終了・中止・POWER/BACKの全経路でIMCR10へ
  0x02を書いて復帰し、IMR10読み戻しで確認する。

## 第4段階: 蓋スイッチ探し（GPIO/PFC・IRQ入力、2026-12-17）

出典は上記SH7724 User's Manual: Hardware Rev.1.00。
Section 48 Pin Function Controller (PFC) Table 48.1（p.1991-1998）、
Table 48.2（p.1999-2000）、48.2.1 PACR（p.2003）、
48.2.24 PADR（p.2048）。INTCは13.3.1 ICR0（p.303-304）、
13.3.2 ICR1（p.305）、13.3.5 INTREQ00（p.309-311）。

- 第3段階の実機結果: RTC PRIマスク（IMR10 15->17->15、
  restored OK）で40秒減光なし。蓋を閉じても画面は消えず。
  蓋消灯もRTC周期処理配下とみられるため、アプリ側で蓋閉じを
  検知できる入力ビットを探す。
- ポートはA,B,C,D,E,F,G,H,J,K,L,M,N,Q,R,S,T,U,V,W,X,Y,Zの23個。
  データレジスタPxDRは0xA4050120から（A〜Sは+2刻みで
  0xA4050120〜0xA405013E、T〜Zは0xA4050160〜0xA405016C）、
  8ビットR/W。制御レジスタPxCRは0xA4050100〜0xA405011Eと
  0xA4050140〜0xA405014C、16ビットR/W（Table 48.2）。
- PxDR読み取りの意味（48.2.24、他ポートも同文）: 汎用ポート
  入力状態のピンはピン状態が読める。出力状態と、汎用ポート
  以外の機能（多重化機能）のピンはレジスタ値が読める。
  つまり蓋スイッチがPxDRで見えるのは、OSがそのピンを
  汎用ポート入力に設定している場合だけ。読み取りでクリア
  される等の副作用は記載なし。
- PxCRのピン別モードは2ビット×8（pin0がbit1-0、pin7が
  bit15-14）: 00=他機能、01=ポート出力、10=ポート入力
  （プルアップMOS ON）、11=ポート入力（プルアップMOS OFF）
  （48.2.1）。結果画面では変化ビットごとにこのモードを
  func/out/inPU/in と併記し、入力ピン（inPU/in）の変化を
  本命候補として区別できるようにした。
- IRQピンはPTZ7〜PTZ0の多重化機能1（IRQ7〜IRQ0、Table 48.1）。
  INTREQ00（0xA4140024、8ビット）のbit7〜0がIRQ0〜IRQ7の
  要求状態で、INTPRI00/INTMSK00のマスク設定に影響されない。
  読み取り自体は状態を変えず、クリアは書き込み操作
  （13.3.5）。実機値の解釈: ICR1=AB00よりIRQ0/1/2は低レベル
  検出、IRQ3は高レベル検出、IRQ4〜7は立下りエッジ検出
  （13.3.2のIRQnS: 00=立下り、01=立上り、10=低レベル、
  11=高レベル。IRQ0Sがbit15-14）。INTPRI00=DD500000より
  優先度はIRQ0=D、IRQ1=D、IRQ2=5、他0。INTMSK00=10より
  IRQ3だけマスク済み。ICR0=80C0よりNMIL=1（NMIピンHigh）、
  LVLMODE=0。レベル検出のIRQは、蓋を閉じている間INTREQ00の
  該当ビットが立つはずで、IMASK=0xFで割り込みを受けなくても
  読み取りで見える見込み。
- ICR0（0xA4140000、16ビット）bit15 NMILはNMIピンの入力
  レベルそのもの（13.3.1）。蓋がNMIに来ている可能性も含めて
  監視対象に入れた。
- KEYSCレジスタは監視対象から除外した。キーマトリクスの
  走査ノイズが混ざるうえ、読み取り副作用を確証していないため。
  PxCR自体は静的設定なので監視せず、基準取得時に1回読んで
  モード併記にだけ使う。
- 第4段階の方式（F6）: マーカー表示後にPxCRと対象25レジスタ
  （PxDR×23、INTREQ00、ICR0）を読む。蓋を開けたままENTERで
  3秒の基準取得（その間にちらついたビットは除外）。続いて
  最大60秒監視し、本人が蓋を約5秒閉じて開け直し、ENTERで
  終了。基準と異なるビットを蓄積し、レジスタ名・base・diff・
  nowと変化ビット一覧（PxDRはピン名とモード、INTREQはIRQ番号、
  ICR0 bit15はNMIL）を表示する。監視中はIMASK=0xFのまま
  （減光せず、OSも蓋に反応しない）。このテスト自体は
  レジスタへ一切書かない。
