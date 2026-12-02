# O renderer do jogo (N3)

Mapa das funções do jogo que escrevem comandos da GPU (RSX) no buffer de comandos, gerado por
`scripts/analysis/gcm_map.py` a partir do código traduzido das duas edições (23/11). É o ponto de partida da Parte 15,
N3, do `PLANO0.6.1.md`: as funções do nível mais alto que um renderer nativo substitui.

## Como o jogo monta os comandos

O jogo escreve os comandos direto no buffer: cada cabeçalho é `(count << 18) | método`, montado no PPU com `lis`
(o `count`) e `ori` (o método NV4097). A ferramenta acha esse par no C++ traduzido. Não pega métodos calculados a
partir de um índice (texturas por unidade, por exemplo) nem os comandos que a `libgcm` monta: esses ficam para a
próxima versão do mapa.

## Resultado

De 18.864 funções traduzidas na normal (19.376 na Premium), **32 escrevem comandos**, nas duas edições as mesmas:
3 de desenho, e o resto de passe (alvos de render, limpeza, viewport) e de material (shaders, blend, stencil, alpha,
cull). Os desenhos do jogo inteiro passam por **3 funções**. "0 chamadores" quer dizer chamada só por ponteiro
(tabela virtual).

| Camada | Normal (BLJS10220) | Premium (BLJS10219) | Chunk | Chamadores diretos | Métodos |
|---|---|---|---|---|---|
| draw | `func_00456548` | `func_00457DC8` | 015 | 9 | `DRAW_ARRAYS`, `SET_BEGIN_END` |
| draw | `func_00456B38` | `func_004583B8` | 015 | 4 | `DRAW_INDEX_ARRAY`, `SET_BEGIN_END`, `CLEAR_SURFACE`, `SET_COLOR_MASK`, `SET_CONTEXT_DMA_COLOR_A`, `SET_CONTEXT_DMA_COLOR_B` e mais 7 |
| draw | `func_005B4718` | `func_005B5F90` | 020 | 1 | `DRAW_INDEX_ARRAY`, `SET_BEGIN_END`, `SET_INDEX_ARRAY_ADDRESS` |
| pass | `func_0009FCC4` | `func_0009FCC4` | 002 | 0 | `SET_SCISSOR_HORIZONTAL` |
| pass | `func_000A0F0C` | `func_000A0F0C` | 002 | 1 | `SET_CONTEXT_DMA_COLOR_A`, `SET_CONTEXT_DMA_COLOR_B`, `SET_CONTEXT_DMA_ZETA`, `SET_SURFACE_CLIP_HORIZONTAL`, `SET_SURFACE_COLOR_TARGET`, `SET_SURFACE_FORMAT` e mais 2 |
| pass | `func_00173C08` | `func_001750C8` | 005 | 0 | `SET_SURFACE_COLOR_TARGET` |
| pass | `func_0017BDCC` | `func_0017D28C` | 005 | 1 | `SET_SURFACE_COLOR_AOFFSET` |
| pass | `func_003F4AC8` | `func_003F6348` | 014 | 0 | `SET_SURFACE_CLIP_HORIZONTAL` |
| pass | `func_004557B8` | `func_00457038` | 015 | 0 | `SET_CLIP_MIN`, `SET_VIEWPORT_HORIZONTAL` |
| pass | `func_004557C8` | `func_00457048` | 028 | 1 | `SET_CLIP_MIN`, `SET_VIEWPORT_HORIZONTAL` |
| pass | `func_0045582C` | `func_004570AC` | 028 | 8 | `SET_CLIP_MIN`, `SET_VIEWPORT_HORIZONTAL` |
| pass | `func_0045716C` | `func_004589EC` | 028 | 3 | `CLEAR_SURFACE`, `SET_COLOR_MASK`, `SET_CONTEXT_DMA_COLOR_A`, `SET_CONTEXT_DMA_COLOR_B`, `SET_CONTEXT_DMA_ZETA`, `SET_SURFACE_CLIP_HORIZONTAL` e mais 4 |
| pass | `func_004571B4` | `func_00458A34` | 029 | 3 | `SET_COLOR_MASK`, `SET_CONTEXT_DMA_COLOR_A`, `SET_CONTEXT_DMA_COLOR_B`, `SET_CONTEXT_DMA_ZETA`, `SET_SURFACE_CLIP_HORIZONTAL`, `SET_SURFACE_COLOR_TARGET` e mais 3 |
| pass | `func_004571F8` | `func_00458A78` | 029 | 3 | `SET_COLOR_MASK`, `SET_CONTEXT_DMA_COLOR_A`, `SET_CONTEXT_DMA_COLOR_B`, `SET_CONTEXT_DMA_ZETA`, `SET_SURFACE_CLIP_HORIZONTAL`, `SET_SURFACE_COLOR_TARGET` e mais 3 |
| pass | `func_004575A0` | `func_00458E20` | 015 | 2 | `CLEAR_SURFACE`, `SET_COLOR_CLEAR_VALUE` |
| pass | `func_0045926C` | `func_0045AAEC` | 015 | 0 | `SET_COLOR_MASK`, `SET_CONTEXT_DMA_COLOR_A`, `SET_CONTEXT_DMA_COLOR_B`, `SET_CONTEXT_DMA_ZETA`, `SET_SURFACE_CLIP_HORIZONTAL`, `SET_SURFACE_COLOR_TARGET` e mais 3 |
| pass | `func_00459270` | `func_0045AAF0` | 029 | 3 | `SET_COLOR_MASK`, `SET_CONTEXT_DMA_COLOR_A`, `SET_CONTEXT_DMA_COLOR_B`, `SET_CONTEXT_DMA_ZETA`, `SET_SURFACE_CLIP_HORIZONTAL`, `SET_SURFACE_COLOR_TARGET` e mais 3 |
| pass | `func_00459D44` | `func_0045B5C4` | 015 | 0 | `CLEAR_SURFACE`, `SET_COLOR_CLEAR_VALUE`, `SET_SCISSOR_HORIZONTAL`, `SET_ZSTENCIL_CLEAR_VALUE` |
| pass | `func_0045C338` | `func_0045DBB8` | 015 | 2 | `CLEAR_SURFACE`, `SET_COLOR_CLEAR_VALUE`, `SET_ZSTENCIL_CLEAR_VALUE` |
| pass | `func_004689A0` | `func_0046A220` | 016 | 9 | `SET_ALPHA_TEST_ENABLE`, `SET_CULL_FACE`, `SET_CULL_FACE_ENABLE`, `SET_DEPTH_TEST_ENABLE`, `SET_FRONT_FACE`, `SET_BLEND_ENABLE` e mais 4 |
| material | `func_0009FD98` | `func_0009FD98` | 002 | 0 | `SET_CULL_FACE_ENABLE` |
| material | `func_000A03DC` | `func_000A03DC` | 002 | 0 | `SET_TRANSFORM_CONSTANT_LOAD` |
| material | `func_000A1E18` | `func_000A1E18` | 002 | 1 | `SET_SHADER_PROGRAM` |
| material | `func_0045A3F4` | `func_0045BC74` | 015 | 0 | `SET_COLOR_MASK` |
| material | `func_0045A3F8` | `func_0045BC78` | 029 | 9 | `SET_COLOR_MASK` |
| material | `func_0046912C` | `func_0046A9AC` | 016 | 0 | `SET_ALPHA_FUNC`, `SET_BLEND_EQUATION`, `SET_BLEND_FUNC_SFACTOR`, `SET_STENCIL_FUNC`, `SET_STENCIL_OP_FAIL` |
| material | `func_00469130` | `func_0046A9B0` | 029 | 6 | `SET_ALPHA_FUNC`, `SET_BLEND_EQUATION`, `SET_BLEND_FUNC_SFACTOR`, `SET_STENCIL_FUNC`, `SET_STENCIL_OP_FAIL` |
| material | `func_00479050` | `func_0047A8D0` | 016 | 0 | `SET_TRANSFORM_CONSTANT_LOAD`, `SET_TRANSFORM_PROGRAM`, `SET_TRANSFORM_PROGRAM_LOAD`, `SET_VERTEX_ATTRIB_INPUT_MASK` |
| material | `func_0047A240` | `func_0047BAC0` | 016 | 0 | `SET_SHADER_CONTROL`, `SET_SHADER_PROGRAM`, `SET_VERTEX_ATTRIB_OUTPUT_MASK` |
| other | `func_0045B158` | `func_0045C9D8` | 015 | 1 | `INVALIDATE_L2` |
| other | `func_0046944C` | `func_0046ACCC` | 016 | 0 | `INVALIDATE_L2` |
| other | `func_00469450` | `func_0046ACD0` | 029 | 6 | `INVALIDATE_L2` |

## Medido em jogo (23/11)

Com a opção de build `PORT_DRAW_PROBE=ON` (desligada por padrão), as funções de desenho da edição
(`recompile.json`, `chunk_anchors` "draw") ganham um wrapper que conta cada chamada pelo endereço de retorno de
quem chamou (`port/core/draw_probe.cpp`); `PORT_DRAW_PROBE=<segundos>` imprime as chamadas por segundo. Rota com
`scripts/perf/drive_game.sh` e um save avançado, edição normal, GPU integrada:

| Fase | `func_00456548` (`DRAW_ARRAYS`) | `func_005B4718` (indexado) | `func_00456B38` |
|---|---|---|---|
| Logos e vídeo | 360/s | — | — |
| Menu principal e lista de missões | ~4.800/s | — | — |
| Luta (STG02) | ~9.250/s | ~2.160/s | nunca |

As constantes dos métodos de desenho (`0x1808`, `0x1814`, `0x1824`) só aparecem dentro dessas 3 funções: **todo
desenho do jogo passa por elas**. O RSX conta mais desenhos por quadro (340–800) porque cada chamada divide o
desenho em vários lotes de comando. Quem chama:

| Caminho | Normal | Premium | Chamadas |
|---|---|---|---|
| 2D: menus, telas e HUD | `func_0044F468` (chamada por `func_004502C8`) | `func_00450CE8` (`func_00451B48`) | 95% do `DRAW_ARRAYS` nos menus, ~150 por quadro na luta |
| Passes de tela cheia | `func_0045ACE8` (8 chamadores) | `func_0045C568` | 4 por quadro em todas as fases |
| Cena 3D | `func_005B2488` (chamada por `func_005B2930`, `func_005B3960`, `func_005B3EC0`) | `func_005B3D00` (`func_005B41A8`, `func_005B51D8`, `func_005B5738`) | ~36 por quadro na luta, cada uma em vários lotes |

`func_00456B38` não apareceu nas rotas medidas (menus, carregamento, luta).

## A lista de comandos do motor (23/11)

O caminho 2D não chama o RSX direto: `func_0044F468` (Premium `func_00450CE8`) é o **interpretador de comandos de
render do próprio motor**. Recebe em `r4` um registro cuja primeira palavra é a operação (0 a 52, despachada por
tabela de saltos em `0x0044F4B4`) e em `r3` o objeto de dispositivo de render; `func_004502C8` percorre a lista e
chama o interpretador para cada registro. Medido com `PORT_DRAW_PROBE` (o wrapper conta a operação de cada
registro): ~100 mil comandos por segundo nos menus e no HUD, sempre na mesma proporção.

| Operação | Por segundo | Handler | O que faz |
|---|---|---|---|
| 5 | ~58.500 | `func_00456AD0` | estado de render: alpha test, blend, cull, depth |
| 35 | ~17.600 | `func_00470E78` (cauda para `func_00470E7C`) | a decodificar |
| 9 | ~4.650 | `func_00456548` | **o desenho**: `DRAW_ARRAYS` (campos +4, +8, +C) |
| 20, 21, 23, 34 | ~4.500 cada | `func_004559E4`, `func_00455ABC`, `func_004559C0`, `func_00470FA0` | um de cada por desenho: gravam campos do dispositivo (`+0xCC`, `+0xD8`, `+0xDC`, `+0xE4`; a 23 zera `+0xCC`…`+0xF4`) |
| 32 | ~1.300 | `func_00470BE0` | a decodificar |
| 39, 41, 36, 37 | 120–780 | `func_00470B48` | a decodificar (estado de material) |
| 1 | 240 | `func_0045582C` | viewport (`SET_VIEWPORT_HORIZONTAL`, `SET_CLIP_MIN`) |
| 11, 12 | 0–240 | `func_0045A21C`, `func_0045A3F8` | blocos de estado (alpha, blend, cull, `INVALIDATE_L2`) |
| 25 | 60 | `func_0045ACE8` | passe de tela cheia |
| 42–45 | 60–120 | dentro do interpretador | blocos grandes sem chamadas, a decodificar |

As operações não falam com a GPU: gravam o estado num objeto de dispositivo (vários campos são ponteiros para
objetos do motor com tabela virtual), e só o desenho (op9) lê esse estado e emite os comandos RSX. **Um passe nativo
substitui o desenho em cima desse dispositivo**: ler os buffers, texturas, shaders e o estado que ele guarda e
desenhar em Vulkan, em vez de deixar `func_00456548` montar comandos do PS3.

## O dispositivo de render (23/11, em decodificação)

`PORT_DRAW_DUMP=<n>` (com `PORT_DRAW_PROBE`) registra, nas primeiras n chamadas de cada lugar que desenha, os
argumentos, os primeiros 0x200 bytes do dispositivo e o começo de cada objeto para que ele aponta. O desenho recebe
`r3` = dispositivo, `r4` = tipo de primitiva do motor, `r5` = primeiro vértice, `r6` = quantidade. Visto até aqui:

| Campo | Conteúdo |
|---|---|
| `+0x00`, `+0x08` | tabelas virtuais (a classe do dispositivo, uma interface) |
| `+0xB0`, `+0xB4` | largura e altura da tela (1280, 720) |
| `+0xC0` | objeto de superfície (endereço na memória do RSX, 1280×720): o alvo de render atual |
| `+0xCC` | declaração de vértices: objeto com a lista de elementos (tipo, uso, deslocamento) |
| `+0xD4` | flags do desenho (0 no passe de tela cheia, `0x101`/`0x109` nos sprites) |
| `+0xD8` | buffer de vértices fixo (endereço na memória do RSX, tamanho, contagem), no passe de tela cheia |
| `+0xDC` | endereço dos vértices deste desenho: memória do RSX no passe de tela cheia, um buffer circular na memória principal nos sprites |
| `+0x100`…`+0x10C` | o buffer de comandos RSX (início, fim, posição atual) |

Um sprite é desenhado como 6 vértices (dois triângulos) de **24 bytes**: posição em float3, cor RGBA8 e coordenada de
textura em float2. O passe de tela cheia usa 4 vértices de um buffer fixo. A textura não está nesses campos:
deve vir das operações 35/32 (a decodificar).

## Material: efeitos, texturas e samplers (23/11)

As operações 30–41 trabalham num **gerenciador de efeitos** (`*(TOC+0x3790)`), no estilo CgFX: o handle do comando
(`+0x8`) tem o efeito nos 16 bits altos (tabela em `gerenciador+0x5C`) e o parâmetro nos 16 baixos (tabela em
`efeito+0x70`). Os efeitos têm nome dentro do objeto (`efeito+0x4`). Com `PORT_DRAW_DUMP`, a sonda segue esses
handles e despeja efeito, parâmetro e, na op34, o objeto de textura.

| Operação | Registro | O que faz |
|---|---|---|
| 32 | efeito `0x20` | escolhe o efeito: `SH_PRETRANS_TEX_COL_P` no 2D (vértices já transformados, textura × cor) |
| 30 | efeito `0x1F` | vem antes da 32 (técnica ou passe; a confirmar) |
| 34 | parâmetro `0x8D`, valor = objeto de textura | liga uma textura ao sampler global `S_Simple` (efeito `0`, `GLOBAL`, `0x91` parâmetros) |
| 35 | parâmetro `0x8D`, índice 0/1/4/5, valor 3/3/2/2 | estado do sampler (wrap U/V, filtros) |
| 41 | ponteiro para dados, parâmetros `0x9`, `0xA`, `0xB`, `0x61` | constantes lidas da memória (matrizes ou vetores) |

O **objeto de textura** (classe com tabela virtual `006BD440`, a mesma do alvo de render em `dispositivo+0xC0`) tem
em `+0x04` o endereço na memória do RSX e em `+0x48` um ponteiro para um `CellGcmTexture` completo. O da tela de
logos: formato `0x88` (DXT5), 1 mip, 2D, remap `0xAAE4`, 2048×1024, pitch `0x2000`, offset `0x03214000`.

Com isso, um desenho 2D tem tudo o que precisa para ser feito em Vulkan sem comandos RSX: o efeito (shader trivial),
a textura (o `CellGcmTexture`, que o backend já sabe ler), o sampler, os vértices (24 bytes, no `dispositivo+0xDC`),
o alvo (`dispositivo+0xC0`) e o estado de render da op5 (campos do dispositivo ainda a mapear).

## Passe nativo do 2D, etapa 1: captura (23/11)

Opção de build `PORT_NATIVE_PASS` (desligada por padrão; `port/graphics/native_pass.cpp`). Os mesmos wrappers da
sonda passam os comandos do motor e os desenhos do caminho 2D para um rastreador de estado: a op32 dá o efeito, a op34
a textura (o `CellGcmTexture` do objeto), a op35 o sampler, e no desenho os vértices são copiados do buffer circular.
O estado de render não precisa ser rastreado: a op5 emite blend, depth e cull direto no buffer de comandos RSX
(`func_004689A0`), onde o motor RSX os vê. `PORT_NATIVE_PASS=capture[:<segundos>]` imprime o que foi capturado; nada
do que o jogo desenha muda.

| | Logos e título | Menus | Luta |
|---|---|---|---|
| Desenhos do caminho 2D por segundo | ~1.480 | ~4.700 | ~4.050 |
| Capturados com `SH_PRETRANS_TEX_COL_P` | ~1.145 | ~3.940 | ~3.275 |

- Efeitos no caminho 2D: `SH_PRETRANS_TEX_COL_P` (a maioria), `SH_PRETRANS_TEX_COL_MUL_P`, `SH_PRETRANS_COL_P` (sem
  textura) e, nos menus, `SH_BLOOMFAKE_EXTRACT_FILTER_P`, `SH_BLOOMFAKE_DOWN_FILTER_P` e `SH_BLOOMFAKE_FILTER_P`.
- Texturas: só DXT1 (`0x86`), DXT3 (`0x87`) e DXT5 (`0x88`), que o Vulkan desenha direto (BC1/BC2/BC3).
- Primitivas do motor: 2 (lista de triângulos, 6 vértices por sprite) e 4 (4 vértices, quadros de tela cheia).
- Exemplo: sprite de 6 vértices, textura DXT5 512×256 em `0x033F4000`, primeiro vértice (-0,400, 0,356, 1,0), cor
  branca, UV (0, 0).

## Passe nativo do 2D, etapa 3: substituição (23/11)

`PORT_NATIVE_PASS=hud` (no build com a opção `PORT_NATIVE_PASS`). Um desenho do caminho 2D com o efeito
`SH_PRETRANS_TEX_COL_P`, textura DXT1/3/5 e a declaração de vértices dos sprites não roda como código do jogo:

1. **PPU** (`native_pass.cpp`): o registro (triângulos já no layout do host, textura, sampler) vai para uma fila; o
   wrapper roda o flush de estado do próprio jogo (`func_00455E08`, âncora `draw_flush`: é ele que liga o alvo de
   render, de forma preguiçosa) e grava no buffer de comandos, no lugar do desenho, um `NO_OPERATION` com
   `0xBA7E0000 | id`. Sem espaço no segmento, o desenho do jogo roda.
2. **Motor RSX** (`rsx_engine_bridge.c`, `eng_native_draw`): ao chegar no marcador, desenha o registro com o alvo, o
   estado de render, o viewport e o scissor daquele ponto da sequência; shader próprio (vértice: só os atributos
   0, 3 e 8, para casar com o layout compacto; fragmento: `textura × saturate(cor)` e o alpha test do estado RSX); a
   textura pelo cache do motor.

Resultado, GPU integrada: título, menu principal, tela de configuração da missão e o HUD da luta (retrato, barra de
vida, minimapa, estilo, painel de tutorial) **iguais** aos do motor RSX. ~3.700 desenhos nativos por segundo no
título, ~8.800 nos menus, ~7.300 na luta; o resto (tela cheia, outros efeitos e formatos) continua com o jogo.
**Premium** (BLJS10219): o mesmo passe, com as âncoras e os deslocamentos de TOC da edição (`recompile.json`:
`toc_effect_manager` `0x3818`, `toc_primitive_table` `0x3888`, `0x88` adiante da normal). O título da Premium (com o
selo "PREMIUM TV SOUND EDITION") e o menu saem iguais ao motor RSX, ~3.700 desenhos nativos por segundo.

Custo, STG02 60 s, GPU integrada, máquina livre: sem os ganchos 51,4 fps (busy 18,48 ms); com os ganchos e o passe
desligado 51,3 (18,56); **com o passe nativo 52,0 (18,26)**, p95 23,2 ms nos três: o PPU deixa de montar os comandos
RSX dos sprites. Diagnóstico: `PORT_NATIVE_PASS=hud-both` (o nativo e o do jogo, um sobre o outro) e `PORT_NATIVE_DEBUG=1|2|3`
(magenta, só textura, só cor). O que custou achar: o vertex shader embutido do motor declara os 16 atributos, e com
o layout compacto a cor e a UV caíam nas entradas erradas; e sem o flush do jogo o alvo de render nunca era ligado.

## Passe nativo do 2D: mais efeitos e tela cheia (23/11)

`PORT_NATIVE_PASS=hud` registra a cada 5 s por que cada desenho ficou com o jogo (efeito, declaração, contagem).
Na rota logos → título → menus → luta, sobravam `SH_PRETRANS_COL_P`, `SH_PRETRANS_TEX_COL_MUL_P` e
`SH_PRETRANS_TEX_P`, e os passes de tela cheia.

**Os programas de cada efeito.** O flush de estado do jogo liga o programa de fragmento antes do marcador, então o
motor sabe qual é, e `RSX_ENGINE_SHADER_DUMP` dá a tradução:

| Efeito | Programa (`location 0`) | O que faz |
|---|---|---|
| `SH_PRETRANS_TEX_COL_P` | `0x01223480` | `textura × saturate(cor)` |
| `SH_PRETRANS_COL_P` | `0x012235C0` | `saturate(cor)` |
| `SH_PRETRANS_TEX_COL_MUL_P` | `0x01223540` | `rgb = tex.a·(1−tex.rgb)·cor.rgb·cor.a`, `a = tex.a·cor.a`; a textura no alvo 1 |
| `SH_PRETRANS_TEX_P` | `0x01221000` | `textura` (o vídeo de abertura) |

Os quatro estão em `rsx_engine_bridge.c` (`kEngNativeColour`), com o alpha test do estado RSX. O registro leva o tipo
(`PORT_NATIVE_TEX_COL` …) e o motor guarda um pipeline por tipo e estado.

**Textura pela unidade 0.** O registro levava a textura da op34 no sampler global `S_Simple`; o `SH_PRETRANS_TEX_P`
usa outro parâmetro, e o vídeo saía com uma textura velha. Na hora do marcador, a unidade 0 do RSX já tem a textura e
o sampler certos (o flush do jogo os ligou; batem com o registro em ~95% dos casos, e os outros eram o vídeo). O
motor agora usa o próprio bind (`sink_bind_textures`), que trata alvos de render, profundidade, cópias de feedback e
qualquer formato. Os campos de textura e sampler saíram do registro.

**Tela cheia.** Declaração de 20 bytes `{1,3,0,0, 8,2,0xC,0}`: posição float3 e coordenada float2, num buffer fixo na
memória do RSX, sem cor. A cor é o valor atual do atributo 3 com a regra do caminho de arrays do motor (nunca escrito
vale branco). O quadro de cor de tela cheia (`SH_PRETRANS_COL_P` sem textura) sai branco e opaco por cima dos logos
da abertura, o que o desenho do jogo não faz, com o mesmo estado (blend desligado, sem profundidade nem stencil,
mesmo alvo); o atributo 3 aponta para a memória principal com tamanho 0 e stride 0. Até entender, esse caso fica com
o jogo.

Resultado, GPU integrada, edição normal e Premium: logos, vídeo, título, menus, configuração da missão, cena de
carregamento e luta iguais ao motor RSX. Na luta, ~7.500 desenhos nativos por segundo e ~360 com o jogo (os filtros
`SH_BLOOMFAKE_*` e `SH_MATERIAL_SHADOW_P`); na cena com profundidade de campo, também DOF, FXAA, gauss e radial
blur. STG02 60 s: 48,9 fps com o passe desligado, **49,7** com ele (máquina mais lenta que na medição anterior).
Diagnóstico: `PORT_NATIVE_EFFECTS=<lista>` limita os efeitos nativos; `PORT_NATIVE_DEBUG` registra o programa de
cada efeito e, nos passes de tela cheia, os arrays de vértice e o estado.

## Passe nativo: o shader pelo programa ligado, e os filtros de tela cheia (23/11)

**O nome do efeito não serve nos passes de tela cheia.** `PORT_NATIVE_PROBE=<n>` grava, depois de um desenho que o
jogo fez, um `NO_OPERATION` `0xBA7D0000 | efeito`, e o motor descreve o que o desenho usou (programa, unidades de
textura, constantes, alvo, arrays de vértice). Mostrou que a op32 fica velha nos passes de tela cheia: o "quadro de
cor" branco era na verdade a **cópia de textura** (programa `0x01221000`) de um alvo de render, e o motor desenhava
cor pura porque confiava no nome.

**O motor escolhe pelo programa.** No marcador, o motor pega o par de programas que o flush do jogo ligou
(`eng_pipeline_get`: tradução em cache, hash estrutural do programa de fragmento, unidades amostradas, constantes) e:

- se o hash está em `kEngNativePrograms`, desenha com o shader escrito à mão para aquele programa, com as constantes e
  texturas do jogo (`C[i]`, `S(unidade, uv)`, `L(uv, lod)`);
- se não, desenha o mesmo registro com a tradução do programa do jogo, com o layout de vértices que o vertex program
  dele lê (`eng_vertex_layout`; o layout fixo de três atributos punha a UV no lugar da cor). Isso é a rede de
  segurança; com `PORT_NATIVE_DEBUG` cada programa novo que cai nela é registrado.

O PPU não filtra mais pelo efeito: lê a declaração de vértices de forma genérica (posição float3, cor de 4 bytes tipo
9 ou 5, coordenada float2) e aceita lista, *strip* e leque.

**Programas com shader nativo** (os hashes são iguais nas duas edições):

| Programa | O que faz |
|---|---|
| `b232746bc7864749` | sprite: textura × cor |
| `b9a97ce6812306eb` | sprite: cor |
| `0a9d5f2af539481f` | sprite: cor escurecida pela textura, textura no alvo 1 |
| `0a5f2826bc7492d5` | cópia de textura (composições, vídeo) |
| `4aee957cd2006214` | bloom: realce (limiar `C0.x`) |
| `eb9e84f065412dac` | bloom: redução de 4 amostras |
| `38d60a2ecfc7e46f` | bloom: composição com a cena |
| `fc192b89a2eade06` | profundidade de campo: fator de desfoque pela profundidade |
| `9e5442311c2e6b9f` | profundidade de campo: redução de 4 amostras |
| `95e5e66b86551cae` | profundidade de campo: mistura nítida/desfocada |
| `e721c77062f5c3b6` | gauss 5×5 (13 amostras, deslocamento e peso nas constantes) |
| `a2f8fe6ed13c85ad` | radial blur (até 16 amostras em direção ao centro) |
| `cb6f65c49800f61d` | FXAA 3.11, variante de console |

Resultado, GPU integrada, edição normal e Premium: logos, vídeo, título, menus, configuração da missão, cutscene com
profundidade de campo e luta iguais ao motor RSX, e **nenhum desenho do caminho 2D com o jogo** (antes ~360/s na luta,
~900/s nas cenas); nenhum programa caiu na tradução nessa rota. `PORT_NATIVE_PROGRAMS=none` (tudo pela tradução)
também sai igual, o que valida a rede de segurança. STG02 60 s: 52,7 fps com o passe e 53,1 sem, numa segunda
medição (a primeira deu 57,4 contra 51,8; a variação entre execuções é dessa ordem): custo neutro. O radial blur ainda
não foi comparado quadro a quadro (aparece pouco na rota).

## Cena 3D, etapa 1: os lotes como registros (28/11)

O desenho indexado (`func_005B4718`; Premium `func_005B5F90`) desenha **um lote** de uma malha, e tudo o que ele
precisa está no objeto do lote (`r3`):

| Campo | Conteúdo |
|---|---|
| `+0x50` | quantidade de desenhos (0: nada a fazer) |
| `+0x52`, `+0x54` | quantidade de streams e a lista: 8 bytes cada, atributo, tipo, tamanho, stride, palavra de offset (local em bit 31) |
| `+0x68` | quantidade de índices (16 bits, triângulos) |
| `+0x6C` | offset do buffer de índices na memória local |

`r5` diferente de zero marca o passe só de profundidade, que liga apenas os atributos 0, 1 e 7. Programas,
constantes, texturas e estado de render já estão no buffer de comandos, postos antes por outras funções. O
dispositivo vem do TOC (`toc_render_device`: `0x63F4`, Premium `0x647C`), e logo depois há o contador de
estatísticas (triângulos e chamadas). A função começa com `cellGcmSetInvalidateVertexCache` e termina com
`cellGcmFlush` (âncora `gcm_flush`: `func_00618344`, Premium `func_00619BBC`).

`PORT_NATIVE_3D` (no build com `PORT_NATIVE_PASS`):

- `check`: o PPU decodifica cada lote e, depois do desenho do jogo, um marcador `0xBA7C0000 | slot` faz o motor
  comparar com os arrays de vértice e o buffer de índices que o desenho pôs. Rota logos → luta: **606.208 de 606.208**
  lotes iguais na edição normal, **626.688 de 626.688** na Premium.
- `draw`: no lugar do desenho do jogo vai um marcador `0xBA7B0000 | slot`; o PPU soma as estatísticas e roda só o
  `cellGcmFlush` do jogo. O motor põe os arrays e o índice e desenha os triângulos em blocos de 256, a partir do
  registro. ~14–16 mil lotes por segundo na luta, todos pelo registro; cutscene e luta iguais ao motor RSX nas duas
  edições.

Custo: ver "Custo das etapas 3D, medido de novo" abaixo (a primeira medição desta etapa não ligou o passe). Por
enquanto fica opcional: o ganho do 3D não vem de mover a montagem dos comandos, e sim dos próximos passos.

## Cena 3D, etapa 2: os programas de fragmento da cena com shader nativo (28/11)

A rota logos → luta usa **50 programas de fragmento** (estrutura, sem as constantes; 226 pipelines). 13 já tinham
shader escrito à mão (2D e tela cheia). Os outros **37 são da cena 3D**: materiais com 3 ou 4 alvos (G-buffer),
descarte por alfa, sombra projetada na unidade 3 (comparação com o mapa de profundidade quando a textura é de
profundidade), rampa de luz na 7, mapas nas 1, 2, 4 e 5, neblina e profundidade empacotada nos alvos 1 e 2. Têm de 40
a 128 linhas cada, e o mesmo programa aparece com e sem a comparação de sombra.

**Transcritos da tradução, conferidos contra ela.** Escrever 37 materiais desse tamanho à mão, sem erro de canal ou
de sinal, não é realista. `scripts/shaders/fp2native.py` lê a tradução de um programa (o `pipeN.ps.hlsl` de
`RSX_ENGINE_SHADER_DUMP`) e tira a máquina de registradores: cada escrita vira um valor próprio, cada valor guarda só
os componentes que alguém lê, valores lidos uma vez ou cópias entram no leitor, e as formas da tradução viram o
vocabulário do template. O resultado faz a mesma conta da tradução, nada é reordenado. Em seguida,
`scripts/shaders/fpcheck.py` interpreta os dois (a tradução com banco de registradores, máscaras de escrita e escritas
condicionais) com entradas, constantes e texturas aleatórias e compara todos os alvos e o descarte. Os 50 programas
(incluindo as variantes com sombra) batem em 300 sorteios cada. Num teste de sensibilidade, o verificador pegou 28 de
30 mutações aleatórias dos corpos; as duas que passaram não mudam o resultado. Os testes
(`tests/test_fp2native.py`) fazem o mesmo com um programa inventado.

**O template é um só para 2D e 3D** (`eng_native_ps`): a mesma interface da tradução (entradas, arrays de textura e
sampler, buffer de constantes `C[n]` e `fp_alpha`), `T<u>` / `TP<u>` / `SL<u>` para as unidades que o programa
amostra (busca normal, projetiva e com nível; comparação de sombra igual à da tradução quando a unidade tem textura de
profundidade), `IP(tcN)` (entrada dividida por w), `col`, o guarda de NaN em cada alvo e o teste de alfa. A tabela
(`kEngNativePrograms` mais a tabela gerada `src/native/rsx_native_programs.inc`, ver abaixo) guarda, por programa, o corpo, quantos
alvos ele escreve, os bits de `SHADER_CONTROL` para os quais foi escrito e a quantidade de constantes.

**Onde entra.** Em `eng_pipeline_get`: quando o hash do programa está na tabela, o pipeline sai com o vertex program
traduzido e o **shader de fragmento nativo**, e o descompilador de programas de fragmento não roda. Isso vale para o
3D pelo registro, para o motor RSX e para a rede de segurança do passe 2D. Se o pipeline precisar de algo que o
template não faz, fica a tradução e o motivo vai para o log: controle de shader diferente, outra quantidade de
constantes, saída sRGB, gama ou expansão de sinal na busca, coordenadas não normalizadas, textura 3D, ou cubo onde o programa não lê um. Também
fica a tradução se o shader nativo não compilar. O passe 2D continua usando o próprio vertex shader só com os 13
programas escritos à mão, que leem apenas cor e uma coordenada.

`PORT_NATIVE_SHADERS=1` liga, `0` desliga; sem a variável, segue o passe nativo (`PORT_NATIVE_PASS`).
`PORT_NATIVE_PROGRAMS=none` ou `=<nomes>` continua filtrando a tabela. Com `PORT_NATIVE_DEBUG`, a cada 20 mil desenhos
o log mostra quantos foram nativos e quais programas foram pela tradução.

A Premium desenha dois programas a mais na rota (`9b2634a316f7758b`, um material de 3 alvos, e `4b7c0207a5984319`),
transcritos e conferidos do mesmo jeito: **39 programas da cena**, 52 no total.

Resultado, GPU integrada, rota logos → luta: na edição normal, **todos os desenhos com shader nativo, nenhum pela
tradução**. Na Premium, todos menos um: `6a7541d3b2edff15`, 1 desenho na rota inteira, que não apareceu no dump. Nenhum
shader falhou ao compilar. Cutscene e luta saem iguais ao desenho pela tradução nas duas edições (sombras, luz, neblina,
HUD). Custo: ver "Custo das etapas 3D, medido de novo" abaixo. O ganho está em não depender do descompilador para
esses programas.

## Cena 3D, etapa 3: vertex programs nativos, e as tabelas geradas localmente (28/11)

**Vertex programs pelo mesmo caminho.** `fp2native.py` e `fpcheck.py` agora tratam também a tradução de vertex
programs. A tradução usa registradores de entrada, temporários e de saída; as saídas começam em (0, 0, 0, 1) e uma
entrada que o layout não traz vale (0, 0, 0, 1). A multiplicação segue a regra do NV40 (`vp_mul`: 0 vezes qualquer
coisa é 0), e a textura de vértice (`VT<u>`) é a do skinning: três matrizes de osso por vértice. A rota usa **22 vertex
programs**, identificados pelo hash do código (`eng_vp_hash`; um vertex program não tem constantes embutidas), os
mesmos nas duas edições. Cada um dá um único corpo em todos os pipelines que o usam, com layouts de entrada diferentes,
e bate com a tradução de cada um. `eng_native_vs` monta o shader para o layout e as unidades de textura de vértice do
pipeline. Se um par nativo não compila, os dois voltam para a tradução. O dump de shaders agora grava o hash do vertex
program (linha `vp` do `.fp.txt`).

**As tabelas são geradas na máquina de quem compila.** Os corpos transcritos são os programas do próprio jogo. Por
isso não ficam no repositório: vão para `src/native/` (fora do git, como `src/recomp/`), e o motor só os inclui se
existirem (`__has_include`). Sem eles, tudo o que a tabela escrita à mão não cobre é desenhado pela tradução, como
antes. Para gerar:

1. Rodar o jogo com `RSX_ENGINE_SHADER_DUMP=<pasta existente>` e `PORT_NATIVE_SHADERS=0`, para o dump guardar as
   traduções, passando pelas telas que se quer cobrir. Vários dumps podem ser combinados.
2. `python3 scripts/shaders/make_tables.py <pasta> [<pasta> ...]`. Ele transcreve cada programa a partir de todos os
   pipelines que o usam, exige um único corpo e confere contra as traduções. O que não passar fica de fora e continua
   pela tradução, com o motivo no relatório. O script também marca o motor para ser recompilado.
3. Recompilar.

Com os dumps da rota: 40 programas de fragmento (os 39 da etapa 2 mais `6a7541d3b2edff15`, um material de 4 alvos com
sombra de 4 amostras e reflexo de ambiente, que aparece uma vez no começo da rota) e 22 vertex programs.

Resultado, GPU integrada, rota logos → luta: **todos os desenhos com vertex e pixel shader nativos, nenhum pela
tradução**, nas duas edições (920 mil desenhos na normal, 940 mil na Premium). Imagem igual. Sem as tabelas, o mesmo
build roda tudo pela tradução.

## As 12 missões nas tabelas (30/11)

`scripts/perf/test_suite.py shaders` rodou as 12 missões nas duas edições com o dump ligado (24 dumps, nenhuma missão
para refazer). Fora das tabelas da rota apareceram **49 programas de fragmento e 16 vertex programs**: de 4 a 17 e de 1
a 8 por missão. Com os dumps antigos e os novos juntos, as tabelas têm **83 programas de fragmento e 37 vertex
programs** (eram 40 e 22). Nenhum dos anteriores saiu nem mudou de corpo.

**Cena com mapa cúbico.** Na primeira geração, 51 programas não foram transcritos, 18 deles já cobertos. Quando uma
unidade tem um cubo, a tradução declara cada textura separada (`rsx_texN`, não `rsx_tex[N]`), e o `fp2native.py` só
conhecia a segunda grafia. São 1200 pipelines dos dumps novos, sempre com o cubo na unidade 8. Agora o transcritor e o
conferidor leem as duas (`read_translation`).

Nessa geração ficaram pela tradução:

- Fragmento, 6 programas que leem o cubo: `0901213bda0d9e6b`, `26ff82bbed6acb13`, `3b813f4166b72c74`,
  `97093a0cc6a24e9f`, `cad77d3410cdcaec`, `f9a3f9dd62c014c1`. O modelo nativo não tinha busca em cubo (ver abaixo).
- Vértice, 1 programa com registrador de condição: `528d62339af551cc`.

**Cobertura no jogo** (`test_suite.py native`: passe 2D, lotes 3D e shaders nativos, GPU integrada, 12 missões por
edição, nenhum shader recusado na compilação):

| | Normal | Premium |
|---|---|---|
| Desenhos | 22.780.000 | 21.660.000 |
| Pixel pela tradução | 165.276 (0,73%) | 164.792 (0,76%) |
| Vértice pela tradução | 141 | 101 |
| Missões sem nenhum desenho pela tradução | 5, 9 e 11 | 5, 9 e 11 |

Nas outras missões a parcela pela tradução fica entre 0,5% e 1,1% dos desenhos, menos na 8 (STG07): 8,0% na normal e
7,3% na Premium. Os programas contados pela tradução são os 6 do cubo (329.312 dos 330.068 desenhos), o vertex program da missão 10 (é a única com desenhos
de vértice traduzidos) e um programa de fragmento novo, `459b7959ae789c49`: 98 desenhos, só na missão 3 (STG13) das
duas edições. Ele não apareceu em nenhum dump. Faltam 658 desenhos sem programa: a lista
sai em pedaços e outra mensagem do log às vezes a corta.

Nas capturas de uma luta por missão, lado a lado com as da coleta (tradução), não se vê defeito. São momentos
diferentes: não é comparação pixel a pixel.

## Busca em mapa cúbico (01/12)

O `fp2native.py` escreve a busca no cubo como `CU<u>(direção)`, o `fpcheck.py` a confere e o motor a monta
(`eng_native_ps`): com cubo, cada textura é declarada separada, porque o backend Vulkan usa outro layout nesses
pipelines. O programa só usa o shader nativo se as unidades que ele lê como cubo são as que têm um cubo ligado. Uma
textura 3D continua recusada. Os 6 programas do cubo entraram nas tabelas: **89 programas de fragmento e 37 vertex
programs**, sem mudança nos outros. `tests/test_native_shaders.sh` monta os shaders de fragmento nativos (os
escritos à mão, os das tabelas locais e um inventado com cubo), com e sem sombra, e compila todos com o
`glslangValidator`. As duas edições foram recompiladas e os testes sem jogo passam.

**No jogo** (`test_suite.py native`, missões 1, 3, 4, 6 e 8, que juntas usam os 6 programas): normal, 41 de 10.000.000
de desenhos com pixel pela tradução, todos na missão 3 (antes: 125.021 de 9.360.000 nas mesmas missões); Premium,
nenhum de 9.700.000 (antes: 126.872 de 9.480.000). Nenhum desenho de vértice pela tradução e nenhum shader recusado na
compilação. O programa listado é o `459b7959ae789c49`, que não está nas tabelas. A primeira rodada da missão 1 da
normal parou no menu de golpes e foi refeita. Nas capturas não se vê defeito (momentos diferentes da luta, não é
comparação pixel a pixel).

## Os dois programas que faltavam (01/12)

- **`528d62339af551cc`, vértice, missão 10.** O transcritor lê o registrador de condição dos vertex programs
  (`cc[n]`, e a gravação sob condição). A condição dele é uma igualdade, que entradas aleatórias quase nunca atingem:
  o `fpcheck.py` agora faz também rodadas com as constantes zeradas, que passam pelo outro lado.
- **`459b7959ae789c49`, fragmento, missão 3.** Só aparece no fim de algumas lutas. Veio de uma coleta da missão 3 com
  200 s de luta (`--stage-seconds 200`).

O transcritor e o conferidor liam só a primeira gravação de cada bloco. Nenhum bloco dos dumps grava duas vezes, mas
agora os dois leem todas e recusam o que não entendem (`stores`). As tabelas têm **90 programas de fragmento e 38 vertex
programs**: todos os programas dos dumps, sem mudança nos anteriores. O teste de compilação inclui os vertex
programs. Testes sem jogo passam nas duas edições.

Conferência no jogo (missões 3 e 10, 200 s de luta, uma partida por missão e edição):

| Edição | Missão | Desenhos | Pixel pela tradução | Vértice pela tradução |
|---|---|---|---|---|
| Normal | 3 | 4.120.000 | 0 | 0 |
| Normal | 10 | 2.740.000 | 101 | 0 |
| Premium | 3 | 4.300.000 | 0 | 0 |
| Premium | 10 | 2.560.000 | 0 | 0 |

Nenhum shader nativo falhou ao compilar. Na missão 10, o vértice pela tradução era 141 (normal) e 101 (Premium) com
lutas mais curtas. O log não conta os desenhos de cada programa nativo, então o zero não prova que os dois programas
foram usados: é indício forte para o `528d62339af551cc` (apareceu nas duas partidas anteriores da missão 10) e mais
fraco para o `459b7959ae789c49` (apareceu em três das quatro anteriores da missão 3, de 24 a 74 desenhos). As imagens
do início das lutas não mostram defeito visível; não mostram esses dois programas em particular.

As lutas longas acharam um programa de fragmento novo, `dcca0b5015fdf024` (missão 10, edição normal, 101 desenhos).
Não está em nenhum dump e segue pela tradução: falta coletar.

## Custo das etapas 3D, medido de novo (28/11)

As primeiras medições das três etapas 3D não valiam. As variáveis foram passadas ao `bench_combat.py` como um
argumento só (`"A=1 B=2"`, que vira `A="1 B=2"`), então os dois lados de cada par rodaram com a mesma configuração.
Agora o script recusa esse formato. Ao refazer, apareceram mais dois problemas no script:

- Com o passe nativo e o 3D pelo registro, o jogo não emite mais os próprios comandos de desenho: o `[fstat]` caía
  para 11 desenhos por quadro, o script nunca via a luta (limite de 550) e ficava apertando O no tutorial. Agora os
  marcadores do passe (`0xBA7E`, `0xBA7B`) contam como desenhos, um por desenho do jogo que substituem.
- O tutorial pausa a luta, mas a cena continua animando atrás dele, então a contagem de desenhos não fica parada e o
  script não apertava START. Agora, a cada 2,5 s, o script lê um quadro da janela e procura o rótulo START do
  tutorial pelo contraste com a caixa: o rótulo pisca e sobe e desce alguns pixels. A referência é um recorte de um
  quadro do próprio jogo, feito com `--make-tutorial-ref` e guardado em `analysis/bench/`, fora do git. Leva de 1 a
  4 ms por quadro; nos quadros de teste, acertou todos com tutorial e nenhuma outra tela.

Resultado (STG02 60 s, GPU integrada, quatro medições por configuração em duas rodadas de ordem inversa):

| Configuração | fps | Média |
|---|---|---|
| 2D nativo | 54,5; 51,8; 52,0; 49,4 | 51,9 |
| 2D nativo e 3D pelo registro | 56,4; 48,7; 49,1; 52,4 | 51,7 |
| 2D, 3D pelo registro e shaders nativos | 49,7; 48,3; 52,9; 55,5 | 51,6 |

As três empatam: a variação entre execuções (±3,5 fps) é maior que qualquer diferença. Mover os desenhos e os
shaders para o lado nativo não custou nada mensurável, e também não ganhou nada.

## Fps com as tabelas completas (01/12)

Mesmo executável (edição normal, tabelas 90 e 38), `PORT_NATIVE_PASS=hud` e `PORT_NATIVE_3D=draw` nos dois lados; só
muda `PORT_NATIVE_SHADERS`. STG02, 60 s de luta, GPU integrada, partidas alternadas, 5 válidas por lado:

| | Tradução | Shaders nativos |
|---|---|---|
| Pior trecho de 5 s (média; mín. a máx.) | 52,7 (52,4 a 53,2) | 52,6 (52,2 a 53,0) |
| Média de fps | 58,0 | 58,3 |
| p99 (ms) | 23,2 | 23,1 |
| 1% mais lento (fps) | 30,8 | 31,0 |
| Quadros acima de 33 ms | 19,4 | 20,2 |
| ms ocupados, ajustado a 650 desenhos por quadro | 15,57 | 15,44 |

**Empate**: as diferenças são menores que a variação entre partidas. Das 10 partidas da rodada, uma de cada lado foi
descartada pela regra do teste (média abaixo de 400 desenhos por quadro: o jogo ficou fora da luta). Um par extra
foi jogado em seguida, então 3 dos 5 pares são da rodada original, 1 é do par extra e as outras duas partidas válidas
não têm par. A luta da STG02 não passa por todos os programas novos, e a edição Premium não foi medida.

Decisão: os shaders nativos ficam, mesmo com o empate, porque reduzem a dependência da tradução. Continuam desligados
por padrão, junto com o passe nativo.

## Contagem por programa nativo (01/12)

Com `PORT_NATIVE_DEBUG`, o log diz também, a cada 20.000 desenhos, quantos usaram cada programa nativo
(`pixel by program`, `vertex by program`) e, na hora, o primeiro desenho de cada um (`first draw`): os desenhos depois
do último bloco de 20.000 nunca entram na contagem, e um programa raro podia sumir aí. O `test_suite.py` soma tudo na
tabela "Native programs drawn" do relatório, dos menos usados para os mais usados. Testes sem jogo passam nas duas
edições.

Primeira partida com a contagem (missões 3 e 10, 200 s de luta, 12,3 milhões de desenhos):

| Edição | Missão | `459b7959ae789c49` (pixel) | `528d62339af551cc` (vértice) | Pela tradução |
|---|---|---|---|---|
| Normal | 3 | 81 desenhos nativos | - | 0 |
| Premium | 3 | 175 desenhos nativos | - | 0 |
| Normal | 10 | - | 52 desenhos nativos | 126 de pixel e 126 de vértice |
| Premium | 10 | - | 125 desenhos nativos | 0 |

**Os dois programas são desenhados pelos shaders nativos nas duas edições**, e nenhum falhou ao compilar. Os 126 são
de um programa de pixel novo, `586e8a695d415d87`, e de um ou mais vertex programs cujo hash o log não registra;
pixel e vértice vieram no mesmo bloco de 20.000. Como o `dcca0b5015fdf024`, só apareceu em uma partida. Em programas
raros a missão 10 muda de uma partida para outra.

## Coleta durante as partidas nativas (01/12)

Com os shaders nativos ligados, `RSX_ENGINE_SHADER_DUMP` grava só os programas que não estão nas tabelas. Um que está
nas tabelas, mas caiu na tradução por causa do estado, fica de fora: o dump dele daria um segundo corpo ao mesmo
programa e o `make_tables.py` o tiraria das tabelas. A parte `native` do `test_suite.py` liga o dump
(`native/<árvore>/mN/dump`, aceito pelo `make_tables.py`), lista os novos em `collected` (`result.json`) e mostra o
hash dos vértices traduzidos (`vertex by translation` no log). Testes sem jogo passam.

Primeira coleta assim, três partidas da missão 10 normal (200 s de luta cada):

| Partida | Pela tradução | Coletado |
|---|---|---|
| 1 | 604 de pixel, 604 de vértice | `586e8a695d415d87` (pixel) e `5fbb7804405da3e3` (vértice) |
| 2 | 202 de pixel | `dcca0b5015fdf024` (pixel) |
| 3 | 45 de pixel | `dcca0b5015fdf024`, de novo |

Os três transcrevem e passam no conferidor, e estão nas tabelas: **92 programas de fragmento e 39 vertex programs**,
sem mudança nos 90 e 38 anteriores. As duas edições foram recompiladas e os testes sem jogo passam.

Conferência com essas tabelas (missão 10, 200 s de luta, uma partida por edição): 0 desenhos pela tradução em 2,56
milhões (normal) e 2,66 milhões (Premium), e nada novo coletado. O `dcca0b5015fdf024` foi desenhado pelo shader nativo
na Premium (262 desenhos). O `586e8a695d415d87` e o vértice `5fbb7804405da3e3` não apareceram em nenhuma das duas:
ainda não foram vistos em uso nativo. Nenhum shader falhou ao compilar.

## Galeria, loja, preparação e Rider Road (01/12)

Visita às telas nas duas edições, guiada à mão por `drive_game.sh`, com os shaders nativos e a coleta ligados (save
copiado; a compra na loja foi na cópia): menu principal, galeria (figuras, loja, sons, dados), opções, mapa da Crônica,
escolha de personagem, preparação ("briefing": técnicas, habilidades), abertura da missão, tutorial, pausa e Rider Road.

| Edição | Desenhos | Pela tradução | Coletado |
|---|---|---|---|
| Normal | 3.340.000 | 461 de pixel | `71a5e7b42d26b5bd` |
| Premium | 3.820.000 | 1.475 de pixel | `71a5e7b42d26b5bd` |

Até a entrada na Rider Road nada foi coletado: os menus, a galeria, a loja e a preparação já usam só programas das
tabelas. O `71a5e7b42d26b5bd` apareceu na missão da Rider Road (normal e Premium), transcreve e passa no conferidor.
Já está nas tabelas: **93 programas de fragmento e 39 vertex programs**, sem mudança nos anteriores; as duas edições
foram recompiladas e os testes sem jogo passam. Os 28 desenhos a mais na soma da Premium vêm de uma linha do log
cortada por outra thread.

Conferência na primeira missão da Rider Road (Sobrevivência 1, Wizard), uma partida por edição: 0 desenhos pela
tradução em 7,3 milhões (normal) e 11,3 milhões (Premium), sem nada coletado e sem falha de compilação. O
`71a5e7b42d26b5bd` foi desenhado pelo shader nativo nas duas: 6.554 e 12.306 desenhos.

Esta visita não cobre tudo: só uma missão da Rider Road, uma da Crônica e parte das listas da loja e das figuras.

## As 12 missões com luta longa (01/12)

As 12 missões nas duas edições, 200 s de luta, tabelas 93 e 39, coleta ligada: 90,5 milhões de desenhos. Duas partidas
ficaram paradas num menu e foram refeitas (abaixo); valem as refeitas.

| Missão | Normal | Premium |
|---|---|---|
| 9 | 3.077 de pixel: `298350562cc67bc5` | 6.897 de pixel: `298350562cc67bc5` |
| 12 | 310 de pixel: `bac976fe701539be` | 311 de pixel (`bac976fe701539be`) e 4 do par `6c7eca33e67058a4` / vértice `6153c789f970b4ba` |
| 6 | 0 | 132 de pixel: `18df302b2330969e` |
| as outras 9 | 0 | 0 |

Cinco programas novos (4 de pixel, 1 de vértice), todos de lutas longas: com 75 s, as missões 9 e 12 davam zero. Os
cinco transcrevem e passam no conferidor e entraram nas tabelas (02/12): **97 programas de fragmento e 40 vertex
programs**, sem mudança nos anteriores; as duas edições foram recompiladas e os testes sem jogo passam. Ainda não
foram vistos no jogo. Nenhum shader falhou ao compilar.

A missão 1 da Premium parou na lista de técnicas do menu de pausa, e a missão 2 normal parou cerca de 76 s no fim:
os dois menus oscilam um desenho (154/155, 124/125), e o `test_suite.py` só via pausa com a contagem exatamente igual.
Agora aceita diferença de 1 (uma luta calma varia 2 ou mais) e fecha com X as telas abertas do menu de pausa. As duas
refeitas lutaram (5,04 e 4,94 milhões de desenhos, nada pela tradução).

## Próximos passos

1. Pegar também os métodos calculados (texturas, constantes de vértice) e os comandos da `libgcm`, para o mapa de
   material ficar completo.
2. Mapear os campos de estado de render que a op5 grava no dispositivo (blend, alpha, depth, cull).
3. Ver no jogo os 5 programas das lutas longas (missões 6, 9 e 12). Cobrir mais telas (outras missões da Rider Road e da Crônica, outras fases) com `PORT_NATIVE_DEBUG`, escrevendo à mão os programas
   que caírem na tradução.
4. Ligar a opção `PORT_NATIVE_PASS` no build por padrão, com o passe ainda escolhido em tempo de execução, depois de
   cobrir mais telas (galeria, loja, briefing) e o HUD de mais fases.
5. Cena 3D: desenhar os lotes direto no backend, sem passar pelos métodos RSX (vértices pelo registro, como no 2D).
6. Ver no jogo o `586e8a695d415d87` e o vértice `5fbb7804405da3e3` (missão 10) e passar ao `make_tables.py` dumps das outras telas
   (`PORT_NATIVE_DEBUG` lista os programas que ainda caem na tradução).
7. Dar nomes e comentários aos materiais mais usados (o corpo transcrito é exato, mas os valores se chamam `vN`).
