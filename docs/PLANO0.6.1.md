# Plano de desempenho e gráficos: battride-war-recomp

**Versão alvo: 0.6.1.**

Repositório alvo: [robertoqimin/battride-war-recomp](https://github.com/robertoqimin/battride-war-recomp) (partindo da v0.6.0, SDK `sp00nznet/ps3recomp@a6d76c8`).
Referência: [SamiEnazi/infamous2-port](https://github.com/SamiEnazi/infamous2-port) (v0.6.3).

Este documento junta dez coisas:

1. Como o port do inFAMOUS 2 funciona, como referência.
2. O que trazer dele para o Battride: otimizações do lifter PPU e melhorias gráficas.
3. O desbloqueio de fps, para medir melhor.
4. Melhorias próprias do Battride, que não dependem do port do inFAMOUS 2.
5. Os problemas da instalação no Windows: o limite de 260 caracteres, os avisos por falta de assinatura e o
   Windows 10 sem teste.
6. As atualizações que hoje recompilam o jogo inteiro, de 15 a 60 minutos, mesmo quando só a documentação mudou, e
   por que a primeira compilação não pode sumir.
7. O tamanho dos pacotes: 707 MB no Windows e 235 MB no AppImage, contra cerca de 50 MB no infamous2.
8. A interface do launcher: as páginas passam das abas para uma sidebar à esquerda.
9. A Premium TV Sound Edition (BLJS10219), pedida na issue #3.
10. Rodar as duas edições sem nenhuma camada que interprete o PS3 em tempo real (N1 a N4).

No fim há uma ordem única de execução.

> Os ganhos e prazos são estimativas, tiradas das proporções do `docs/PERFORMANCE.md` do Battride e do que o
> infamous2-port mediu no jogo dele. Nada aqui foi medido no Battride. Os itens que dependem de olhar o EBOOT ou de
> rodar o jogo estão marcados.

---

## Sumário

- [Parte 1: como o infamous2-port funciona](#parte-1-como-o-infamous2-port-funciona)
- [Parte 2: onde está o gargalo do Battride](#parte-2-onde-está-o-gargalo-do-battride)
- [Parte 3: regras de medição e adoção](#parte-3-regras-de-medição-e-adoção)
- [Parte 4: fase F, desbloqueio de fps e métrica de folga](#parte-4-fase-f-desbloqueio-de-fps-e-métrica-de-folga)
- [Parte 5: fases 0 a 5, otimizações do lifter vindas do infamous2](#parte-5-fases-0-a-5-otimizações-do-lifter-vindas-do-infamous2)
- [Parte 6: melhorias próprias do Battride (M1 a M10)](#parte-6-melhorias-próprias-do-battride-m1-a-m10)
- [Parte 7: fases G1 a G7, melhorias gráficas](#parte-7-fases-g1-a-g7-melhorias-gráficas)
- [Parte 8: o que não fazer](#parte-8-o-que-não-fazer)
- [Parte 9: instalação no Windows (W1 a W4)](#parte-9-instalação-no-windows-w1-a-w4)
- [Parte 10: atualizações sem recompilar tudo (U1 a U6)](#parte-10-atualizações-sem-recompilar-tudo-u1-a-u6)
- [Parte 11: tamanho dos pacotes (S1 a S3)](#parte-11-tamanho-dos-pacotes-s1-a-s3)
- [Parte 12: interface do launcher (L1)](#parte-12-interface-do-launcher-l1)
- [Parte 13: Premium TV Sound Edition, BLJS10219 (E1 a E5)](#parte-13-premium-tv-sound-edition-bljs10219-e1-a-e5)
- [Parte 14: ordem única de execução](#parte-14-ordem-única-de-execução)
- [Parte 15: as duas edições 100% nativas (N1 a N4)](#parte-15-as-duas-edições-100-nativas-n1-a-n4)

---

## Parte 1: como o infamous2-port funciona

Não é um emulador. É uma **recompilação estática**: o código PS3 do jogo é traduzido para C/C++ e compilado como um
programa nativo de PC, na máquina do jogador e a partir da cópia dele. A tradução acontece uma vez, na instalação.
Depois disso o jogo roda direto na CPU, com os gráficos em Vulkan. No PC de teste do autor, deu 3,4× o fps do RPCS3
no mesmo ponto do jogo.

### O que o Setup faz (`tools/setup_build.ps1`)

1. Verifica o PC e o jogo, que pode ser uma pasta, um `.iso` ou um `.pkg` da PSN com o `.rap`.
2. Baixa cerca de 48 MB de ferramentas: a engine pré-compilada, clang + lld e um Python embutido.
3. Copia o jogo para a pasta do port e baixa dos servidores da Sony o update 1.04 e o firmware do PS3.
4. Descriptografa o EBOOT 1.04 (`EBOOT_upd104.elf`).
5. Traduz o jogo para C/C++:
   - o código PPU, com `ppu_lifter.py`;
   - o código SPU, com `spu_lifter.py`;
   - três módulos de firmware da Sony (liblv2, libsysmodule, libsre), no modo "LLE".

   O clang compila tudo em `Infamous2Game.dll`, ao lado da engine.
6. Opcionalmente faz PGO: treina numa partida automática e recompila.

### O runtime (`engine/`)

- `runtime/`: memória do PS3, syscalls, threads PPU e SPU, PRX.
- `libs/`: as bibliotecas do sistema (arquivos, áudio, input, saves, SPURS).
- Vídeo: lê a FIFO de comandos do RSX e desenha em Vulkan em qualquer resolução. Os fragment shaders do RSX também
  são traduzidos.

### Jobs SPU nativos (`natives/`)

Os jobs SPU mais pesados (Edge geometry, render list e o clipper BSP) foram reescritos em C com AVX2 e verificados
bit a bit contra a versão traduzida. São específicos do inFAMOUS 2.

### Origem do código

| Pasta | O que é |
|---|---|
| `engine/` | Fork do ps3recomp de sp00nznet, mantido no próprio repositório |
| `base/` | O port original de Erik Martins (infamous2-recomp) |
| `patches/port/`, `port_src/` | As mudanças deste projeto sobre o `base/` |
| `natives/` | Os jobs SPU reescritos em C |
| `tools/` | O Setup, o build e as ferramentas de teste |

Tudo é MIT. O `ppu_nv_dirty.py` veio de `soyjxck/ps3recomp`, também MIT.

---

## Parte 2: onde está o gargalo do Battride

Os números abaixo saem do `docs/PERFORMANCE.md` do Battride.

- **O limite é a thread `runTaskMain`**, a thread PPU principal do jogo, entre 85% e 93% de um núcleo. O
  `frame_clock` (walker da FIFO mais draw engine) fica em cerca de 55%, o áudio SPU em cerca de 45% e a GPU não é o
  limite.
- **Na `runTaskMain`:**
  - `func_004B5120`, uma busca numa lista: cerca de 10%, limitada por latência (em média 250 nós por chamada, 20–25
    mil chamadas por segundo, todas acham o nó);
  - os helpers de memória do guest: de 12% a 20%, espalhados por centenas de chamadores. O custo está nos checks,
    não na chamada;
  - `func_005B2930`, a montagem da lista de comandos (chunk 020), que cresce de 5,6 para 10,5 ms nos frames pesados;
  - `func_005C79B4` e os helpers VMX.
- **O jogo se limita a 60 fps** pelo `func_003ABE20`, que dorme milissegundos inteiros e depois gira no timebase até
  o prazo do frame. Por isso as médias de builds diferentes encostam nos 60: por exemplo, 59,4 contra 59,1 fps no
  store gate.
- **O lifter do SDK fixado só tem** `PPU_FENCE`, `PPU_NO_INLINE_LOADS` e `PPU_THREAD_LOCAL`. Cada instrução lê e
  grava `ctx->gpr[]`, `ctx->cr` e `ctx->xer` na memória.
- **No SDK, `vm_base` é uma variável global** (`extern uint8_t* vm_base`), e o executável é PIE.

---

## Parte 3: regras de medição e adoção

Valem para todas as fases.

- **Benchmark:** `scripts/perf/bench_combat.py` na STG02, 60 s de luta, **3 pares intercalados A/B**.
- **Métrica principal:** o `busy_ms` da fase F1, que é o tempo do frame sem a espera do limitador, mais os piores 5
  s e o p95. Nas fases gráficas, use o fps sem limite (F2) ou o tempo de GPU.
- **Regra de adoção:** a mudança entra se melhorar a média e os piores 5 s sem piorar o p95.
- **Verificação:** a build `*_VERIFY` ou `=check` precisa rodar limpa no boot, nos menus e no combate.
- **PGO:** retreinar ao fim de cada fase adotada que mude o codegen, não a cada switch.
- **Fases gráficas:**
  - cada recurso tem um switch, e com tudo desligado a imagem é exatamente a de hoje;
  - comparar `PORT_WINDOW_DUMP` ligado e desligado no mesmo frame, contra as filmagens do jogo original;
  - medir o custo na **Radeon integrada**: o padrão não pode tirar a STG02 dos 60 fps nela;
  - expor no launcher GTK (página Settings) com uma linha dizendo o custo e se precisa reiniciar.

---

## Parte 4: fase F, desbloqueio de fps e métrica de folga

Esta fase vem logo depois da fase 0, porque é ela que mede todas as outras.

**Diferença entre os dois jogos.** O inFAMOUS 2 tem **simulação de passo variável** (o dt é limitado entre 0 e 1/30
s em `func_00089610`), então lá basta um cap no present. O Battride **se limita sozinho** (`func_003ABE20`) e o
vblank é sintetizado a cerca de 60 Hz no `main.cpp`. Os logos duram o mesmo a 20 e a 60 fps, mas isso **não prova**
que o combate usa dt.

### F1: métrica de folga, sem mudar o jogo (cerca de 1 dia)

> **Feito em 19/11.** `include/port_frame_limiter.h` (forçado no chunk 013, como o `port_ppu_native.h`) torna o
> `func_003ABE20` traduzido fraco, e `port/core/frame_limiter.cpp` o chama medindo a espera. O `PORT_FRAME_TIMES` ganhou
> as colunas `limiter_wait_ms` e `busy_ms`; o `frame_report.py` e o `bench_combat.py` mostram média, p95 e p99 do
> `busy_ms` e o fps potencial (logs antigos continuam aceitos). Opção do CMake `PORT_FRAME_LIMITER_WRAP` (ligada).
> Medido na Radeon integrada, STG02: na luta, intervalo 19,59 ms, espera 1,23 ms, **busy 18,38 ms**, fps potencial
> 52,9 (50,7 medido); nos menus, travados em 60, intervalo 16,61 ms, espera 15,22 ms, busy 1,60 ms.
> **A validação do item 4 com `PORT_FPS_LIMIT` não serve:** esse limite é do port (dorme no present, na thread do
> relógio de frames), não do jogo. Sem descontá-lo, o busy vira o intervalo (33,3 ms a 30 fps); descontando o sono,
> cai demais (12,8 ms a 30 fps), porque a thread do jogo continua trabalhando enquanto o relógio dorme. O `busy_ms`
> desconta só o limitador do jogo; com `PORT_FPS_LIMIT` ele não tem sentido. A validação foi feita nos trechos em
> que o próprio jogo trava em 60 (acima).

1. Um wrapper de `func_003ABE20` com o mesmo mecanismo do `ppu_native.cpp` (símbolo fraco). Ele chama o lifted e
   mede quanto tempo ficou dentro.
2. Calcular por frame: `busy_ms = intervalo − espera no limitador`, e daí `fps potencial = 1000 / busy_ms`.
3. Gravar como colunas novas no `PORT_FRAME_TIMES` e mostrar no `frame_report.py` e no `bench_combat.py` (média, p95
   e p99 do `busy_ms`, mais o fps potencial).
4. Validar com `PORT_FPS_LIMIT=20` ou `30`: o `busy_ms` precisa continuar parecido, e a espera vai a cerca de 0
   abaixo de 60.

### F2: uncap para benchmark (1–2 dias)

5. Com `PORT_UNCAP=1`, o wrapper pula a espera e retorna com o mesmo estado do lifted. Comparar num modo `=check`.
6. Se o jogo esperar pelo vblank sintetizado (ver no `PS3_FTRACE`), criar `PORT_VBLANK_HZ` ou passar o flip para o
   modo imediato. Um cap com ritmo uniforme (timer de alta resolução mais spin) segura melhor 120 e 144.
7. Usar o present em `IMMEDIATE` ou `MAILBOX`, para o vsync não virar o novo teto.
8. **Teste de velocidade:** medir na mesma cena, a 60 e sem limite, a animação de um ataque especial, a distância de
   um dash, o timer da missão e uma cutscene em engine.
   - **Mesma duração:** o jogo usa dt. Siga para F3.
   - **Mais rápido sem limite:** o jogo é de passo fixo. O uncap serve só como teste de estresse, e a F1 continua sendo
     a métrica oficial.
9. A rota do `bench_combat.py` é guiada por tempo, então só use F2 no benchmark se o item 8 der "mesma duração".

### F3: 120/144 fps para o jogador (opcional, depende do item 8)

- **Se o jogo usa dt:**
  - cap no launcher (60, 120, 144, sem limite), com 60 como padrão;
  - validar uma sessão inteira da STG02 em 120 e 144: física, hitboxes, IA, câmera e áudio;
  - conferir se o dt tem um limite máximo;
  - manter vídeos e cutscenes no ritmo original.
- **Se o jogo é de passo fixo:**
  - patch na constante de dt (provavelmente um 1/60 em float), com risco em tudo que conta frames (scripts, hitstun,
    janelas de input);
  - interpolação da renderização entre passos, que **não é recomendada** numa recompilação.

  Se nenhuma for viável, a F3 cai e o desbloqueio fica só como ferramenta de medição.

---

## Parte 5: fases 0 a 5, otimizações do lifter vindas do infamous2

O lifter do infamous2 (`engine/tools/ppu_lifter.py`, `ppu_fastpath.py`, `ppu_nv_dirty.py` e `ppu_vmx_flow.py`)
resolve no gerador de código, para todas as funções, o que o Battride fez à mão função a função (`ppu_native.cpp`,
`ppu_vmx.h`, `store_wrap.c`, store gate). No infamous2, a fase 1 sozinha cortou **26% do tempo por frame** no código
PPU da thread principal.

### Fase 0: preparação (cerca de 1 dia)

> **Testado em 19/11 e adiado.** O lifter do infamous2-port v0.6.3 (`1f407ee`), com todos os switches desligados,
> **não** gera o mesmo código que o SDK fixado: o "tudo desligado" dele é o engine do próprio infamous2, um fork mais
> novo do ps3recomp. No EBOOT do Battride ele separou **44.929 funções contra 18.864** (só 9.578 nomes em comum e 270
> corpos idênticos), em **131 chunks contra 84**, e o header exige quatro peças de coerência PPU/SPU que o nosso
> runtime não tem (`ppu_resv_line_note`, `ppu_store_coh_notify`, `g_spu_coh_armed`, `g_spu_coh_bitmap`). Trocar o
> lifter quebraria o que depende da divisão atual (o gancho em `ppu_recomp_015.cpp`, o `-O3` do 029, os fast paths
> de memória dos chunks 015/017/021/029/030, o `func_004B5120` nativo) e os perfis de PGO: 1 a 2 semanas, com
> revalidação do jogo inteiro. O `ppu_disasm.py` dele é idêntico ao do SDK.
>
> **Decisão:** não trocar o lifter. Primeiro a F1 (métrica), depois M5, M3 e G1, e então a **Fase 1 como porte do
> passe** `ppu_nv_dirty.py` (registradores locais) para o lifter do SDK fixado, mantendo funções, chunks, ajustes e
> PGO (o caminho da M4, partindo do código pronto do infamous2).

1. Vendorizar os quatro arquivos em `tools/lifter/`, com os avisos MIT, sem mexer no SDK fixado.
2. Adicionar ao `scripts/build/generate.py` a opção `--lifter vendored|sdk` e um dicionário de switches passado por
   variável de ambiente.
3. **Prova:** o lifter novo, com todos os switches desligados, precisa compilar com os bridges e rodar igual ao
   atual. Aqui aparecem as diferenças de interface com o `a6d76c8`, como o `ppu_recomp.h` ou o `g_trampoline_fn`.
4. Guardar esse build como baseline. Conferir que o símbolo fraco de `func_004B5120` e o `-include` nos chunks
   015/017/021/029/030 ainda batem (`--chunk-lines 80000`).

### Fase 1: registradores locais, o maior ganho esperado (1–2 dias)

> **Em andamento, parada em 21/11 (a Premium veio primeiro; Parte 14).** Porte do passe, sem trocar o lifter:
> `scripts/build/ppu_nv_dirty.py` (vendorizado sem mudanças) e `scripts/build/ppu_lift_nv.py`, que importa o lifter do
> SDK fixado e acrescenta o passe depois de cada `lift_function`, o resumo de liveness vindo dos workers, o `solve` e o
> `expand` na emissão. `PORT_PPU_NV=1` no `generate.py` (desligado por padrão; entra na chave do cache da U2);
> `PORT_PPU_NV_VERIFY=1` gera a forma de verificação. No EBOOT: as mesmas 18.864 funções e 84 chunks, **nenhuma
> mantida na forma original**, 11,7 de 36,8 milhões de write-backs mantidos (68% cortados), liveness em 11 rodadas;
> o lift leva 494 s (86 s sem o passe). **Falta:** compilar a forma de verificação e jogar sem nenhum `[nv-verify]`,
> depois o A/B. **Memória:** a forma de verificação com 4 jobs encheu RAM e swap e o systemd-oomd matou o app (20/11);
> compilar com `-j2`.
>
> **Verificado e medido em 29/11: correto na rota, sem ganho; não adotado.** A `func_0061A558` (133 mil linhas, dados
> traduzidos como código: 41 mil instruções inválidas desde a primeira linha, nenhuma chamada direta) não compila com
> os registradores em locais em 8 GB, nem com `-O0`. Corpos acima de 40 mil linhas agora ficam na forma original
> (`MAX_LINES` em `ppu_lift_nv.py`): 1 função; 12,0 de 37,4 milhões de write-backs mantidos (68% cortados). Forma de
> verificação: menus, cutscene e 3 minutos de luta na STG02, **nenhum `[nv-verify]`** (outras fases não foram
> verificadas). A/B da forma normal, três pares intercalados, 60 s, Radeon integrada, sem PGO dos dois lados:
>
> | | Atual | Registradores locais |
> |---|---|---|
> | fps | 48,0; 49,1; 52,0 (49,7) | 52,2; 51,1; 47,7 (50,3) |
> | busy (ms) | 20,33; 20,24; 19,10 (19,89) | 18,60; 19,45; 20,44 (19,50) |
> | busy ajustado pelos desenhos (ms) | 19,32 | 19,47 |
> | p95 (ms) | 23,9 | 24,2 |
> | pior 5 s (fps) | 42,2; 42,8; 42,8 | 41,6; 41,6; 41,4 |
> | `runTaskMain` | 94,5% | 94,5% |
>
> O fps de cada partida acompanha os desenhos por quadro que a cena teve (608 a 715 em média, ~1 ms a cada 100), então
> a diferença bruta vem da cena. Ajustado, é empate; o pior 5 s é um pouco menor nos três pares. Executável 8,3%
> maior (103 para 112 MB). Não medido com PGO.
> **Memória:** a forma de verificação com `-j2`, dentro do grupo do app, encheu RAM e swap: em 28/11 o
> systemd-oomd fechou o app de novo (swap 10,7 GB). Compilar num serviço à parte com teto: `systemd-run --user
> --unit=... -p MemoryMax=8G -p MemorySwapMax=0 -p OOMPolicy=continue`, `ninja -j1`.

5. `PPU_NV_LOCALS` e `PPU_MM`, primeiro com `PPU_NV_VERIFY=1`.
6. Somar `PPU_DRAIN_ELIDE`.
7. `PPU_SO_ZERO` só depois de provar que o EBOOT nunca liga XER[SO]: procurar `mtxer`, `addo.`, `subfo.` e as outras
   instruções com o sufixo `o`.
8. Medir os fixes manuais em três variantes: com o `native_004B5120` e o `port_ppu_memory.h`, sem os dois, e só com o
   native.

   O `port_ppu_memory.h` pode conflitar com os gates do `PPU_MM`. Se conflitar, use
   `-DPORT_PPU_FAST_MEMORY=OFF`.

### Fase 2: VMX e ponto flutuante (1–2 dias)

9. Portar o `runtime/ppu/ppu_vmx_sse.h`.
10. `PPU_VMX_SSE` e `PPU_FP_ONE_NAN`, depois `PPU_VMX_FAST`. Rodar `test_vmx_sse.c` e `test_fp_fast.py` junto com o
    `test_vmx_simd.sh`.
11. `PPU_VMX_CLEAN`, `PPU_VMX_INT`, `PPU_FP_SINGLE` e `PPU_FP_CVT`, primeiro com `*_VERIFY=1`.
12. Aposentar as versões SSE do `include/ppu_vmx.h` que o `ppu_vmx_sse.h` passar a cobrir.

### Fase 3: stores e loads mais leves (2–4 dias)

> **Stores mais curtos em `store_wrap.c`, adotados em 30/11.** As leituras não têm o que cortar: 74% das
> amostras de `vm_read32_inl` (7,7% da thread) são a espera do dado, e as conferências são menos de 2%. As gravações
> fora dos chunks com memória inline (7,5% da thread) gastavam 24 instruções e 7 leituras: agora o bitmap de reservas é
> lido pelo endereço, a base é a constante do `PORT_VM_FIXED`, o limite vem pronto (`port_ppu_store_span`) e o teste
> "armado" saiu, porque um bit só é posto junto com ele. As condições que vão para o caminho lento são as mesmas
> (`tests/test_ppu_memory.sh`). Dois A/B de cinco rodadas, só com esta mudança: pior 5 s +0,8 fps (melhor nas cinco) e
> +0,2 (melhor em três, igual em duas). Sozinhos são pouco; ficaram porque nenhuma rodada piorou e o conjunto que os
> inclui foi melhor em todas (M6). O conjunto sem eles não foi medido.

13. `PPU_ST_LEAN`, depois `PPU_ST_PMAP`. O `PPU_ST_PMAP` precisa do `g_ppu_st_pmap` no runtime, atualizado junto com
    o bitmap de reserva (`spu_coherency`, `spu_raw`). Escolha **um** caminho de store só, entre ele e o
    `store_wrap.c` com o `port_ppu_store_end`.
14. `PPU_MOVBE`, que só funciona em CPUs com MOVBE (Haswell ou mais novo, Jaguar ou mais novo). Gerar só quando a CPU
    suportar e documentar as que ficam sem (Penryn, Nehalem).
15. `PPU_TOC_FOLD`, que precisa do `g_ppu_toc_ok` e do `g_ppu_toc_dirty`.
16. `PPU_LEAN_MEM` por último, porque é o mais invasivo:
    - portar `runtime/memory/vm_guard.c` e `vm_guard.h`, que trocam o teste de faixa por guard pages;
    - instalar o handler de falha (SIGSEGV no Linux, VEH no Windows) e registrar `ppu_lean_mem_register`;
    - conferir o poll da palavra de referência no `gcm_bridge.c` com o `test_gcm_jump.sh`.

### Fase 4: chamadas (cerca de 1 dia)

17. `PPU_XINLINE` (com o `PPU_XINLINE_MAX` padrão de 48) e `PPU_ICALL_INLINE`. Acompanhar o tamanho do executável.
18. `PPU_XTAIL` e `PPU_DRAIN_NONE` exigem `musttail`, ou seja, clang. Com GCC, ficam desligados.

### Fase 5: clang + ThinLTO (opcional, 3–5 dias)

19. Um preset `linux-vulkan-clang` com `-O2 -march=native -flto=thin`, link com lld e o cache do ThinLTO.
20. Migrar o PGO: `-fprofile-generate`, depois `llvm-profdata merge`, depois `-fprofile-use`. Adaptar o
    `pgo_train.py` e o `pgo_relpaths.py` (`-ffile-prefix-map`).
21. Medir GCC+PGO contra clang+ThinLTO+PGO. Só se o clang ganhar: ligar `PPU_XTAIL` e `PPU_DRAIN_NONE` e trocar o
    toolchain do AppImage e do pacote Windows (no MSYS2, o ambiente CLANG64).

**Extra:** o `rsx_split.c` do infamous2 divide o walker da FIFO e o draw engine em duas threads. Vale só se o walker
virar o gargalo depois das fases 1 a 3 (veja M9).

---

## Parte 6: melhorias próprias do Battride (M1 a M10)

Estas ideias não dependem do port do infamous2. Saem do profile do Battride e do SDK fixado.

### M1: cache validado para `func_004B5120` (até ~10% da thread) [precisa do EBOOT]

> **Feito em 29/11, ligado por padrão** (`PORT_PPU_LOOKUP_CACHE=0` desliga). Chaves de um contador, inserção só no fim
> e lista duplamente encadeada: o acerto é conferido em O(1). `check`: 10 milhões de buscas, 0 diferenças, 99,98%
> respondidas pelo cache. Seis pares sem PGO: pior 5 s 42,6 → 43,7 fps (todas as partidas com cache acima de todas
> sem); ajustado pelos desenhos, −0,87 ms por quadro (~4,6%). Premium: `check` com 5 milhões de buscas, 0 diferenças. **Com PGO (07/12, Windows):** veja a nota depois das folhas vetoriais.
> Detalhes em `docs/PERFORMANCE.md`; teste em `tests/test_ppu_lookup.sh`.

A busca é limitada por latência, então o caminho é **não andar pela lista**. Em vez de invalidar o cache em toda
função que mexe na lista, **valide o acerto em O(1)**:

- O cache guarda `(cabeça da lista, chave) → nó`.
- Num acerto, ele confere que:
  - `nó+0xC` ainda tem a chave;
  - o nó ainda está na lista, se ele tiver ponteiro `prev` ou de dono;
  - não há nó anterior com a mesma chave. Isso só vale se as chaves forem únicas, o que dá para provar com
    `PORT_PPU_NATIVE=check` em várias sessões.
- Se qualquer verificação falhar, ele anda pela lista como hoje e atualiza o cache.

Se o nó não tiver como provar que pertence à lista, instrumente só as funções de inserção e remoção daquela lista,
com um contador de geração.

### M2: substituições nativas escolhidas pelo profile (5–15%, aos poucos) [precisa do EBOOT]

> **`func_0042D188` feita em 29/11, ligada por padrão** (`PORT_PPU_PAIR_TEST=0` desliga). 89,3% dos pares saem antes de
> salvar registradores; `check`: 32 milhões, 0 diferenças; 400 mil pares sorteados contra a original. Cinco pares sem
> PGO: pior 5 s 43,8 → 45,2 fps (todas as partidas acima de todas sem); ajustado pelos desenhos, de 0,3 a 0,5 ms por
> quadro. Premium: `check` com 35 milhões, 0 diferenças. **Com PGO (07/12, Windows):** veja a nota depois das folhas vetoriais.
> **Laço da paleta de ossos da `func_005AAC60` feito em 29/11, ligado por padrão** (`PORT_PPU_PALETTE=0` desliga; só
> vale depois de gerar o código de novo). `check`: 6,2 milhões de ossos na normal e 6,5 na Premium, 0 diferenças. Cinco
> pares sem PGO: pior 5 s 45,4 → 46,1 fps (melhor em quatro, igual em um), média dentro do ruído; a função caiu de 3,9%
> para 1,8% da thread. A `func_003CA768` é espera de cache em dois pontos, com pouco a ganhar. Próxima do perfil:
> `func_005C79B4` (5,7%, VMX em linha reta).
>
> **Folhas vetoriais reescritas na geração, 29/11, ligadas por padrão** (`scripts/build/vector_leaf.py`;
> `PORT_PPU_VECTOR=0` desliga; só vale depois de gerar o código de novo). 20 funções por edição, 12,2% da thread, com os
> registradores em variáveis locais e os vetores na ordem do processador. `check`: 38 milhões de chamadas em cada
> edição, 0 diferenças. Cinco pares sem PGO: pior 5 s 46,0 → 50,4 fps, −1,28 ms por quadro (−7,4%).
>
> **Medido com PGO em 07/12 (Windows, GTX 1650, STG02):** os quatro juntos (cache do M1, teste de par, paleta e
> folhas vetoriais), comparados com perfis treinados com tudo desligado (`PORT_PPU_NATIVE=0`) e rodando desligado:
> busy 17,03 → 13,95 ms (−18%), 55,5 → 57,6 fps, pior 5 s 50,2 → 53,5, p95 22,2 → 20,8 ms, melhor nos três pares.
> Sem PGO valiam cerca de 3 ms por quadro; com PGO, 3,1. Um de cada vez, no binário do pacote (que exagera, porque o
> fallback fica frio no PGO): paleta e folhas vetoriais pesam mais, depois o teste de par e o cache, todos positivos.
> Detalhes em `docs/PERFORMANCE.md`.
>
> **Também as que chamam outras, 29/11.** Mais 23 funções por edição (43 no total). Sem `check` no jogo (o que as
> chamadas fazem não se desfaz): o sorteio compara o contexto inteiro em cada chamada, 48 mil execuções por edição, 0
> diferenças. Cinco pares sem PGO, 20 contra 43: pior 5 s 50,2 → 51,4 fps (melhor em todos os pares), −0,27 ms por
> quadro com sobreposição. Ficam de fora, por cobertura do sorteio abaixo de 75%: `func_005DBB08`, `func_005C317C`,
> `func_0042ECD8` e `func_005E1D4C` (2,9% da thread).

> **Profile de 29/11, com o M1 ligado** (STG02, 100 s, 52 mil amostras do `runTaskMain`, sem PGO). A busca do M1 caiu
> de 5,5% para 0,25%: os ~10% eram de antes. O resto é plano: `func_005C79B4` 4,7% (VMX em linha reta, sem laço),
> `func_005AAC60` 3,9% com os acessos que faz, `func_0042D188` 3,1%, `func_003CA768` 2,4%, `func_005C8CE0` 2,3%,
> `func_003C7A98` 2,1%; `vm_read32_inl` 8,8%, `__wrap_vm_write64/32` 4,2%/3,7%. `func_005B2930` não está entre as
> primeiras e deixa de ser o primeiro candidato.
> **Primeiro candidato: `func_0042D188`**, o teste de um par de colisores, chamado em laços: salva 19 registradores na
> pilha do guest antes de testar máscaras que descartam o par. Cerca de 73% das suas amostras caem no primeiro terço
> do código (prólogo e testes). Uma versão nativa testa antes e só chama a traduzida quando o par passa. Falta contar
> quantos pares são descartados.

- Um script que lista o top 20 do `runTaskMain` por tempo próprio e inclusivo.
- Candidatos: `func_005B2930`, `func_005C79B4`, `func_005AAC60` e `func_003C7A98`.
- **A técnica principal no `func_005B2930`:** ele escreve palavras em sequência no command buffer da GCM. A versão
  nativa pode checar o limite e a reserva **uma vez por bloco contíguo**, em vez de uma vez por store.
- Cada função entra só com o `=check` limpo e três pares intercalados.

### M3: a base da memória do guest como constante (2–5%, barato)

> **Feito em 19/11 (experimento 3; os 1 e 2 não se aplicam).** No Linux o código traduzido já lia `vm_base` direto,
> relativo ao RIP (`R_X86_64_PC32`, sem GOT), então `hidden` e `-no-pie` não tinham o que ganhar. O custo era outro:
> o valor era relido da memória a cada acesso (19.499 referências no chunk 021 para 18.642 acessos), porque um store
> por `uint8_t*` pode apontar para ele. Agora (`PORT_VM_FIXED`, Linux x86-64) o `alloc_guest_vm` mapeia a memória do
> guest em `0x200000000000` com `MAP_FIXED_NOREPLACE`, sem alternativa (o jogo para com uma mensagem se o endereço
> estiver ocupado), e o `generate.py` (`pin_vm_base`) põe no `ppu_recomp.h` um `#define vm_base` constante que só vale
> nos chunks (`PORT_VM_BASE_CONST`), e protege a redeclaração de cada chunk. No chunk 021: 0 leituras de `vm_base`,
> 15.344 `movabs` da constante; executável 0,8 MB maior. Três pares intercalados na Radeon integrada, sem PGO dos dois
> lados: busy 18,92 → **18,45 ms** (−2,5%), fps 50,3 → 51,4, **p95 26,5 → 23,4 ms**, **pior 5 s 39,6 → 42,8 fps**,
> 1% low 32,0 → 34,5 (p95 e pior 5 s melhores nos três pares). **Pendente:** retreinar os perfis de PGO (as linhas
> dos chunks mudaram) e medir com PGO; o Windows continua com `vm_base` variável.
>
> **Windows, medido em 03/12 e não adotado:** a mesma opção no MinGW (`VirtualAlloc` em 0x200000000000; `b55dda5`,
> revertido), com a toolchain e os perfis de PGO do pacote 0.6.1. Três pares na STG02 deram empate: 57,4 contra
> 57,6 fps, pior 5 s 53,2 contra 53,4, p95 20,8 contra 21,0 ms, e o executável fica 7 MB maior.

Em cada acesso, o endereço do `vm_base` sai do GOT e o GCC não consegue manter o valor num registrador depois de
stores por `uint8_t*` ou de chamadas. Três experimentos, do mais barato ao mais caro:

1. `__attribute__((visibility("hidden")))` no `vm_base`, no `g_trampoline_fn` e no `port_ppu_store_end`.
2. Compilar com `-fno-pie -no-pie`.
3. Mapear a arena num endereço fixo (`MAP_FIXED_NOREPLACE` ou `VirtualAlloc` com endereço), com fallback, e definir
   `vm_base` como constante. Assim um acesso vira `movbe eax, [ea + CONST]`.

Os três mudam todas as funções, então o PGO precisa ser retreinado.

### M4: registradores em locais, no lifter (15–25%, a maior e mais cara)

Generalizar no `ppu_lifter.py` o que foi feito à mão no `native_004B5120`: registradores em variáveis locais,
gravados de volta só antes de chamadas e retornos. Junto com isso, estender a eliminação de campos do CR que nunca
são lidos (parcial no SDK, por volta da linha 750) para o XER[CA] e para o CR entre blocos. Uma build de verificação
compara o `ctx` no retorno de cada função.

**É o mesmo objetivo da fase 1.** Faça uma das duas: portar o `PPU_NV_LOCALS` (mais rápido) ou escrever a própria
passagem.

### M5: timebase via `rdtsc` (0%, ou 10%+ com HPET)

> **Feito em 19/11.** `port/core/timebase.c` com `-Wl,--wrap=ppu_timebase_now` (Linux x86-64, opção
> `PORT_TSC_TIMEBASE`): com TSC invariante (CPUID 0x80000007 EDX bit 8), `rdtsc` e uma multiplicação em ponto fixo
> 32.32, calibrado em 20 ms contra `CLOCK_MONOTONIC` e refinado uma vez por segundo sobre a base inteira, rebaseado no
> relógio do sistema. Cada thread nunca vê o tempo voltar. `PORT_TIMEBASE=os` volta ao caminho do SDK. Teste
> `tests/test_timebase.sh`: mesma época, taxa 1,000000, 0,3 µs de diferença após 3 s, 4 threads sem recuo. Medido
> na Radeon integrada com o kernel em TSC, dois pares: busy 19,76 contra 19,78 ms e 19,72 contra 20,77 ms (ruído; sem
> piora). **Não testado com HPET**: mudar o relógio do kernel é configuração do sistema; quem rodar com HPET pode
> comparar com `PORT_TIMEBASE=os`.

Com HPET como fonte de relógio, o `ppu_timebase_now` custou 11–13% do `runTaskMain`. Quando a CPU tem `constant_tsc`
e `nonstop_tsc`, leia o `rdtsc` direto e escale para os 79,8 MHz do timebase, calibrando uma vez no início. Sem TSC
confiável, fica o caminho atual.

### M6: tabela plana para chamadas indiretas (0–3%) [medir antes]

> **Adotado em 30/11.** No profile, `ps3_indirect_call` e a sua implementação eram ~2,2% do `runTaskMain`:
> umas quinze sondas de diagnóstico por chamada e duas faltas de cache na tabela de dispersão (3 MB). Sem diagnóstico
> pedido, a chamada vai por um atalho com um cache de destinos por thread (`include/port_icall_cache.h`, 16 KB, com
> geração do registro); destino nulo, desconhecido, explícito ou recursão funda seguem pelo caminho de antes.
> `PORT_ICALL_FAST=0` desliga. `tests/test_icall_cache.sh`: 8 milhões de buscas em quatro threads iguais ao registro.
> Cinco rodadas sem PGO, só com esta mudança: pior 5 s 51,2 → 52,3 fps, melhor em todas. Com os stores da Fase 3 e as 43
> funções vetoriais, contra o que estava publicado: 51,6 → 53,3 fps, melhor em todas. Mais 17 funções vetoriais (60)
> foram medidas e não adotadas: −0,4 fps contra as 43 (empate), e tirá-las do conjunto deu +0,8.

Se o `ps3_indirect_call` passar de 1% do `runTaskMain`, troque a busca por uma tabela indexada por
`(alvo − início_do_texto) >> 2`, que devolve o ponteiro da função lifted ou `NULL`.

### M7: BOLT depois do link (2–8%)

- O `llvm-bolt` reordena funções e blocos do binário já linkado. Funciona com GCC (`-Wl,--emit-relocs`).
- O Zen 2 não tem LBR, então use o modo `-instrument`.
- A build do jogador usa `-march=native`, então o profile não casa direto. Teste primeiro só no seu ambiente.
- Como os huge pages renderam pouco (+0,9 fps), espere um ganho moderado.

### M8: tirar trabalho do host da thread principal [precisa rodar o jogo]

> **Perfil de 02/12** (`PORT_PROFILE`, 1000 Hz de tempo de CPU, STG02, 100 s de luta, edição normal, Radeon
> integrada, sem PGO, configuração padrão; 47.334 amostras do `runTaskMain`, que usou 90% de um núcleo; 58,0 fps de
> média, pior 5 s 52,6). Comparado com o de 29/11:
>
> | | 29/11 | 02/12 |
> |---|---|---|
> | Código do jogo (funções `func_*`) | 70,6% | 71,4% |
> | Leituras da memória do PS3 (`vm_read32/64`) | 7,7% + | 9,1% |
> | Gravações (`vm_write32/64`, `stwcx`) | 7,5% | 7,1% |
> | Chamadas indiretas | 1,9% (`ps3_indirect_call_impl`) | 1,0% (`icall_fast`, M6) |
> | `func_005C79B4` | 5,7% | 2,3% |
> | Limitador de quadros | 2,1% | 2,6% |
>
> **O que a M8 procurava quase não aparece:** HLE (0,5%), GCM (0,2%), `sys_lwmutex` (0,1%) e o relógio (1,3%). O
> sampler conta só tempo de CPU: esperas não aparecem.
>
> **O tempo está espalhado.** O código do jogo são 958 funções: as 10 maiores somam 14%, as 30 maiores 28%, as 100
> maiores 49%. A maior tem 2,4%. O único grupo que se destaca são seis funções do chunk 021 (`005C8CE0`, `005C79B4`,
> `005DCFF8`, `005C82BC`, `005DBB08`, `005C317C`), que somam 9,7%. As estimativas da M1 e da M2 ficaram para trás: a
> `func_004B5120` tem 0,01% (já é nativa; a busca, 0,25%) e a `func_005B2930` não aparece.
>
> **As seis do chunk 021 já foram trabalhadas.** Quatro (`005C79B4`, `005C82BC`, `005C8CE0`, `005DCFF8`) já rodam na
> forma reescrita (`vector_leaf`, adotada em 30/11); as outras duas (`005DBB08`, `005C317C`) estavam entre as 17
> reescritas e não adotadas (empate). Dentro das reescritas o tempo é espera por memória: na `005C8CE0`, 55% das
> amostras caem no `bswap` logo depois de uma leitura (a leitura que espera o dado), e três leituras somam 30% dela;
> o laço interno percorre uma lista encadeada (`+0x30` até achar o bit em `+0x48C`), cada passo esperando o anterior.
> Na `005C79B4`, metade é movimento de registradores e vetores. Não há transformação de código que tire essa espera
> sem mudar a semântica; o melhor caso realista é ~1–2% da thread. **Não seguir por aqui.**

Separe no sampler as amostras do `runTaskMain` que caem **fora** do código lifted: callbacks da GCM quando o command
buffer enche, `sys_lwmutex`, `sys_lwcond`, leituras de arquivo. Tudo o que for síncrono e puder ser assíncrono é
ganho direto.

### M9: saber se o walker entra no caminho crítico [precisa rodar o jogo]

Meça quanto o `runTaskMain` espera pelo fence em cada frame.

- **Perto de 0 nos frames pesados:** o walker não importa.
- **Se crescer:** reduza no walker o vertex fetch (22%), a decodificação da FIFO (21%) e os hashes de textura (11%),
  ou divida o walk e o draw engine em duas threads.

### M10: CPUs pequenas

- Garantir que o `thread_affinity.c` nunca ponha o áudio no núcleo do `runTaskMain`.
- Dar prioridade menor ao áudio quando houver menos de 6 núcleos físicos.
- Medir limitando a afinidade do processo no 4600H.

---

## Parte 7: fases G1 a G7, melhorias gráficas

O `vulkan_bridge.c` do Battride é uma cópia local do backend Vulkan do SDK. O infamous2 levou o mesmo backend bem
mais longe (`engine/libs/video/`), então o trabalho é trazer módulos para os bridges, não trocar o backend inteiro.

**O que o Battride já tem:** escala interna até 4×, FSR 1 com nitidez e 16:9 com barras pretas.

### G1: filtro anisotrópico (horas)

> **Feito em 19/11.** `vulkan_bridge.c`: `samplerAnisotropy` ligado quando a GPU tem; `vk_aniso()` aplica
> `maxAnisotropy` só a samplers com mips e filtro mínimo linear, nos dois caminhos (`vk_unit_sampler` e
> `vk_eng_sampler`); sem mip (HUD, alvos de render, sombras) ou com point fica igual. `PORT_ANISO=1..16`, padrão 16,
> limitado ao máximo da GPU; `1` desliga (o caminho de antes, sem nada mudado). Launcher: Settings, Rendering,
> **Texture filtering** (16×, 8×, 4×, 2×, Original). Custo na Radeon integrada, STG02, pares: busy 18,33 contra 17,87
> e 18,20 contra 17,98 ms (desligado contra 16×), GPU 26–27% ocupada nos dois: sem custo mensurável. Nos frames
> salvos, o chão de terra ao fundo fica nítido em 16× e borrado sem; o HUD não muda.

- **Origem:** `vk_postfx.c`, opção `PS3RECOMP_ANISO=1..16`, padrão 16.
- **O que fazer:** aplicar `maxAnisotropy` nos samplers com mip e filtro linear. Point, comparação (shadow maps) e UI
  ficam como estão.
- **Pré-requisito:** a feature `samplerAnisotropy`. Sem ela, 1×.

### G2: AA pós-processado e nitidez (1–2 dias)

- **Origem:** `vk_postfx.c`/`.h`, com `PS3RECOMP_AA=off|fxaa|smaa` e `PS3RECOMP_SHARPEN` (CAS/RCAS).
- **Ordem do pipeline:** SMAA na resolução interna, depois o FSR 1 (que já tem RCAS: não aplique nitidez duas
  vezes), depois o present.
- **O trabalho principal é tirar o HUD do AA.** Achar o último draw da cena antes do HUD com o `PORT_SURFACE_LOG` e o
  hash do fragment program (o memo do `rsx_engine_bridge.c`).
- **Licença:** as texturas de área e de busca do SMAA entram em `third_party/`, MIT, no `THIRD_PARTY_NOTICES.md`.

### G3: MSAA e "thin lines" (2–3 dias)

- **Origem:** `vk_msaa.inc` e `PS3RECOMP_ALPHA_AA`.
- **Quais alvos:** só os do tamanho da tela do guest. Shadow maps, efeitos e glow ficam em 1×.
- **Pontos difíceis:**
  - resolver o multisample antes de cada leitura;
  - o `PORT_DEPTH_SNAPSHOT*` vai precisar de resolve de profundidade;
  - o `PORT_VK_MERGE_PASSES` precisa saber dos alvos multisample.
- **Alpha to coverage** para cercas, fios e folhagem. O teste de alpha escalado pelo mip vale mesmo sem MSAA.
- **Custo:** no infamous2, o 4× tirou cerca de 40% do fps em 1080p. Deixe desligado por padrão.

### G4: sombras em resolução maior (2–4 dias) [investigação]

- **Origem:** `rsx_shadow_res.inc` (`PS3RECOMP_SHADOW_RES`, 2× ou 4×).
- **Mecanismo genérico:** reconhecer o passe de sombra (só profundidade, num zeta quadrado), criá-lo maior e
  reescalar viewport e scissor.
- **Específico do jogo:** o endereço do shadow map, os programas que o amostram e as constantes de offset de texel
  (do tipo 1/1024) no fragment program.
- **Passo 1:** achar o mapa das sombras dos personagens com o `PORT_SURFACE_LOG` numa luta da STG02.
- **Atenção:** o `PORT_SHADOW_REVERSE` já mexe nesse caminho.

### G5: efeitos em resolução cheia (1–3 dias, depende do jogo)

- **Origem:** o bloco `eng_fxres` de `rsx_draw_engine.c` (`PS3RECOMP_FX_RES_TARGETS`).
- **Só vale se o Battride desenhar partículas ou glow num alvo reduzido.** Os primeiros candidatos são os efeitos
  dos ataques especiais.
- **Passo 1:** procurar no surface log alvos de 640×360, 512×288 ou parecidos. Se não houver, a fase cai.

### G6: widescreen real, Hor+ (5+ dias, a mais cara)

- **Origem:** `engine/docs/WIDESCREEN.md`, com duas metades.
  - **Backend (genérica):** alvos e janela no formato da tela, com o HUD composto depois.
  - **Jogo (específica):** um patch no EBOOT que alarga o FOV horizontal das câmeras.
- **Caminho no Battride:**
  - procurar no `patch.yml` do RPCS3 um patch de widescreen para o BLJS10220;
  - se não houver, achar a função que monta a projeção.
- **Riscos:** HUD esticado, culling que corta inimigos nas bordas, cutscenes enquadradas para 16:9. As barras pretas
  continuam como padrão.
- **Ordem:** depois da fase 0, porque o `PPU_PATCH_FILE` vem com o lifter novo.

### G7: pacotes de texturas (1–2 dias)

- **Origem:** `PS3_MODS` e `PS3_MODS_DUMP` em `rsx_draw_engine.c`, mais `rsx_image_io.c` (stb_image).
- **Como funciona:** o dump grava cada textura como PNG pelo hash do conteúdo, e uma pasta de mods substitui a
  textura no upload. O gancho existe, porque o Battride já faz hash de textura no cache.
- **Valor:** é uma porta aberta para a comunidade, não um ganho visual por si só.

---

## Parte 8: o que não fazer

**Já medido e rejeitado no `PERFORMANCE.md` do Battride:**

- `-O3` nos chunks 015 e 021;
- inline de memória em mais chunks ou por função;
- huge pages na arena do guest;
- GameMode;
- timer slack de 1 µs;
- encurtar o intervalo de publicação do fence;
- prefetch na busca da lista.

**Não se aplica ao Battride:**

- os `natives/` do infamous2, que são jobs SPU do Edge específicos do inFAMOUS 2. A SPU de áudio não é o limite;
- SSAO e iluminação "na GPU" (`gpu_ssao.c`, `gpu_light.c`): no inFAMOUS 2 eram jobs SPU próprios, e o Battride não
  tem equivalente documentado;
- o menu F2 dentro do jogo: o launcher GTK já cumpre esse papel. A comparação PS3/seu modo com F3 é um bônus depois
  de G1 a G3.

---

## Parte 9: instalação no Windows (W1 a W4)

**Como está na v0.6.0** (`docs/WINDOWS_PACKAGE.md`):

- O pacote é um zip de 742 MB com Python, GTK 4 e um subconjunto do MSYS2 UCRT64. O jogador extrai à mão para uma
  pasta curta e abre `BattrideWarRecomp.cmd`.
- O pacote aninha arquivos a 124 caracteres de profundidade, então a pasta dele pode ter no máximo 130 caracteres
  (`WINDOWS_PACKAGE_PATH_MAX`). O build aninha cerca de 155 abaixo da pasta de dados, que pode ter no máximo 100
  (`WINDOWS_DATA_PATH_MAX`). O launcher só avisa depois que o zip já foi extraído.
- Nada é assinado:
  - o SmartScreen avisa sobre o conteúdo do zip;
  - o Smart App Control do Windows 11 já bloqueou uma vez o `game-runner.exe` recém-compilado;
  - o Defender escaneia cada arquivo do build e deixa a compilação mais lenta.
- Só o Windows 11 foi testado de ponta a ponta, numa única máquina.

O instalador Inno Setup do `docs/ROADMAP.md` (planejado para a 0.6.1) resolve parte disso: pasta padrão curta e
checagem do caminho antes de copiar. Os itens abaixo complementam o instalador ou atacam a causa.

### W1: o limite de 260 caracteres

> **Preparado no Linux em 02/12, sem teste no Windows.**
>
> - **Medição** (`scripts/release/long_paths.py`, sobre o zip 0.6.0): 30.951 arquivos, o mais fundo com 124
>   caracteres abaixo da pasta do pacote (`include/c++/16.2.0/ext/pb_ds/...`). Com o limite de 130 do importer
>   (`WINDOWS_PACKAGE_PATH_MAX`) dava 255 de 259: cabia por 4.
> - **Corte** (`build_windows_package.py`, `SKIP_DIRS` e `SKIP_PATTERN`): os headers do libclang e o `pb_ds` do C++,
>   o manual do CMake, o `share/gir-1.0` (o PyGObject lê os typelibs), o tema `AdwaitaLegacy` (os 14 ícones do
>   launcher estão no `Adwaita`), `idlelib` e `ensurepip`. No zip 0.6.0: 5.807 arquivos e 16 MB a menos; o mais
>   fundo passa a 112 (folga de 16). Falta: o build completo e o launcher com o pacote cortado.
> - **Build:** os caminhos de objeto ficam abaixo do limite: o importer já usa `.b`, `.b/port` e `.b/build`, e o
>   CMake encurta sozinho (hash) os nomes acima de 250 no Windows. O mais longo é o de um bridge do port, em que a
>   pasta de dados aparece duas vezes. **A junction automática (item 4) ficou de fora:** com os limites de 100 (dados)
>   e 130 (pacote) e o instalador numa pasta curta, ela só ajudaria nomes de usuário acima de 63 letras, e mexeria
>   no `resolve()` sem teste.
> - **Zip não extraído:** o `.cmd` confere se o `pythonw.exe` e o `launcher.py` estão ao lado e, se não, mostra uma
>   caixa ("extraia o zip primeiro") pelo PowerShell.
> - **Instalador:** `packaging/windows/installer.iss` e `scripts/release/build_windows_installer.py` (Inno Setup,
>   sem administrador, `{localappdata}\Programs\BattrideWarRecomp`, recusa pasta acima de 130, atualização que
>   esvazia só `app/` e `usr/`, desinstalação que pergunta pela pasta de dados com Não como padrão, LZMA2 sólido).
>   Testado com um ISCC falso (`tests/test_windows_installer.py`) e, em 02/12, com o ISCC 6.7.3 real (abaixo);
>   falta o ícone e os testes da ROADMAP. **Ícone (07/12):** `packaging/windows/battride-recomp.ico`, feito do SVG do
>   AppImage (agora `packaging/battride-recomp.svg`) por `scripts/release/make_windows_icon.py` (rsvg-convert, 9
>   tamanhos de 16 a 256 em PNG). O instalador o usa no setup, nos atalhos e em "Aplicativos instalados"; ele fica
>   ao lado do pacote, fora do stage do zip. Instalador de 307 MB instalado por cima da instalação de teste da W3:
>   o ícone aparece no `.exe`, no atalho do Menu Iniciar e no `DisplayIcon`, e o atalho abre o launcher. A janela do
>   launcher continua com o ícone do Python; **corrigido em 08/12**: o launcher põe `usr/share/icons` (o SVG do AppImage) no tema de ícones do GTK e usa o mesmo AppUserModelID dos atalhos do instalador, e a janela e a barra de tarefas mostram o ícone do jogo (visto no stage). **Desinstalação com Não** (silenciosa, que fica com o padrão): pasta do
>   pacote, atalho e entrada do registro somem; a pasta de dados fica com os mesmos 42.254 arquivos e o mesmo
>   tamanho. **Com Sim** não foi testada: apagaria a pasta de dados real desta conta (`{localappdata}` não segue a
>   variável de ambiente); pede outra conta de usuário. Ao reinstalar, `/DIR=` com espaço precisa de aspas em volta
>   do argumento inteiro (`"/DIR=C:\Pasta X"`), senão o Inno Setup corta no espaço e instala em outro lugar.
> - **Para a S1 no Windows:** o toolchain leva 963 MB descompactados de bibliotecas estáticas (`.a`): librsvg 172 MB,
>   PyImath 89, openblas 59, as do clang, x265... Cortar pede saber de que pacote vem cada uma (pacman, no Windows).
>   `--ffmpeg-dir` agora também vale com `--bundle` e tira o `ffmpeg` do MSYS2 (e o que só ele puxa) do pacote.
> - **Na montagem:** `build_windows_package.py` pede `--version` (o `package.json` diz `<versão>-windows`).
>
> **Pacote 0.6.1 montado e testado no Windows 11 em 02/12** (Ryzen 5 4600H, GTX 1650, 14 GB):
>
> - **Smart App Control em modo de bloqueio** recusou todo `.exe` novo sem assinatura (o configure do FFmpeg, o
>   `bin2c.exe` dele, o `nasm` recém-instalado) e, a partir das 19:05, também o `libpython3.14.dll` e o `git.exe`
>   do MSYS2, que antes rodavam: o veredito de reputação muda sem os arquivos mudarem. Com ele ligado, nem o pacote
>   nem o build do jogador são confiáveis; o teste seguiu com o SAC desligado. Reforça a W2 e a W2.3.
> - **FFmpeg da S1 no UCRT64** (`build_ffmpeg.sh`, 9.0.3 com nasm): 5 MB; o filme do disco sai em `argb` com o mesmo
>   SHA-1 do FFmpeg 9.0.2 completo do MSYS2.
> - **Tradução quebrada no Windows desde a M2:** o lifter grava os chunks em modo texto (CRLF no Windows) e o hook da
>   paleta compara linhas inteiras: "palette hook: expected one loop from 0x005AAF38 to 0x005AB168". Corrigido no
>   `generate.py` (chunks em LF logo depois do lifter).
> - **PGO retreinado** no layout do importer (`C:\pgo061b`): 2 sessões, 96 perfis, GCC 16.2.0.
> - **Tamanhos:** stage com 23.617 arquivos, o mais fundo com 112 caracteres; zip **501 MiB** (0.6.0: 742 MB);
>   instalador **306 MB** (ISCC 6.7.3; o `installer.iss` tinha uma linha de `[Code]` começando com `[`, que o ISCC
>   lia como seção).
> - **Ponta a ponta pelo instalador** (`/VERYSILENT /CURRENTUSER /DIR=C:\bwr061`, sem administrador), dados em
>   `C:\bwr061d`: importação com download do RPCS3, tradução e compilação com 3 jobs em **21 min**; os 84 chunks com
>   perfil. O jogo rodou 4 min sem entrada: 14.220 quadros, média 16,67 ms, 3 acima de 33 ms, nenhuma função faltando.
> - **PGO fora do build:** 34 avisos `-Wcoverage-mismatch`, todos no runtime do SDK (`ppu_hle.cpp`, `ppu_sysprx.cpp`,
>   `ppu_fs.cpp`) e no `main` (código só do treino). O GCC põe o caminho do arquivo no checksum de linhas, e o SDK
>   fica fora da pasta de build (`F:\...\stage061t` no treino, `C:\bwr061` no jogador). O perfil ainda é usado; só
>   os chunks pesam no desempenho.
> - **Launcher GTK** do pacote instalado (`--screenshot` em cada `--page`, com `APPDATA` e `LOCALAPPDATA` de teste):
>   as cinco páginas abrem pela sidebar, sem erro. Cliques não foram testados.
> - **Atualização sobre a 0.6.0** (cópias do pacote 0.6.0 extraído e da pasta de dados real de 18/11): o instalador
>   por cima deixa 23.618 arquivos, os mesmos de uma instalação limpa (o `[InstallDelete]` tira os da 0.6.0). O Play
>   reusa a importação ("Using previously imported game"), traduz e recompila (identidade de build `recipe` 3 → 4)
>   em 26,6 min com 2 jobs. O jogo carrega o save da 0.6.0 (`LOAD dir='BLJS102200000' (new=0)`), cujos quatro
>   arquivos continuam com o mesmo SHA-256, e roda 3 min a ~16,7 ms por quadro.
> - **Cache fora da pasta de dados:** `pipelines-*.bin` e `spirv.bin` ficam sempre em `%LOCALAPPDATA%\battride-war-port`
>   (`vk_pc_path`, `vulkan_bridge.c`), que no Windows é a pasta de dados padrão; com outra pasta de dados, o cache
>   continua lá.
> - **Zip aberto sem extrair:** o `BattrideWarRecomp.cmd` sozinho em `%TEMP%\Temp1_<zip>\BattrideWarRecomp`, como
>   o Explorer faz ao abrir um arquivo de dentro do zip, mostra a caixa "Battride War Recomp" ("Extract the whole zip
>   first...") e sai com 1, sem iniciar o Python. Simulado com o 7-Zip; o duplo clique no Explorer não foi feito.
> - **Falta:** a matriz W3 em outros Windows e a assinatura (W2).

**W3 neste Windows 11, 02–03/12** (casos de caminho; o Windows 10 continua sem teste):

> - **Pasta com acento quebrava o build** (o lugar padrão de quem tem acento no nome de usuário,
>   `C:\Users\João\AppData\Local\...`). Duas causas: o CMake, sem console como no launcher, lia os includes do GCC
>   (UTF-8) na página do console e passava `-isystem <toolchain>/include`, que quebra o `#include_next <stdlib.h>`;
>   e o `ar`/`ld` do MSYS2 leem os arquivos de resposta na página ANSI ("No such file" em todo objeto com acento).
>   Nomes 8.3 não servem: o CMake os expande de volta. **Corrigido** (`importer.py`, `BUILD_RECIPE` 5): o configure
>   passa pelo Python de console com o console em UTF-8, e o build chega a cada pasta com acento por uma junction
>   ASCII, `%ProgramData%\BattrideWarRecomp\<hash>` (sem administrador, reaproveitada; sem ela, o launcher pede outra
>   pasta antes de compilar). Pacote em `C:\Teste João Silva\Jogo Ação`, dados em `C:\Teste João Silva\Dados 2`:
>   importação e build em 21 min, jogo a ~16,6 ms por quadro. A junction para o F: (Btrfs) também é criada e lida.
> - **Espaço no caminho e pacote em outra unidade (F:):** cobertos pelos mesmos testes.
> - **Instalador sem arquivos ocultos:** o ISCC pula arquivos com o atributo Hidden, e o WinBtrfs marca todo arquivo
>   com ponto assim; faltava o `port/.gitignore`. O `build_windows_installer.py` tira o atributo antes.
> - **OneDrive** (Documentos redirecionado) não foi testado: o pacote e os dados ficam em `%LOCALAPPDATA%`, fora dele.
> - **Junction duplicada (03/12, `6e31eec`):** o Python do MSYS2 junta caminhos com `/` quando `MSYSTEM` existe (o
>   launcher aberto de um shell do MSYS2) e com `\` sem ela; o hash da junction usava o texto, então a mesma pasta
>   ganhava outra junction, o build via outros caminhos e recompilava tudo. O hash agora usa uma grafia só.
> - **Pasta movida quebrava a atualização (03/12, `3c9b0dd`):** o `CMakeCache.txt` guarda os caminhos da fonte e do
>   build e recusa configurar de outro lugar ("CMakeCache.txt directory ... is different"). Com a pasta de dados ou
>   o pacote movidos (ou a junction trocada), uma atualização que precisasse recompilar falhava no configure. O
>   `base.json` grava os dois caminhos; se mudam, a pasta de build recomeça.
> - **Caminho longo no instalador silencioso (03/12, `1888f4d`):** com `/DIR=` e `/VERYSILENT` a página da pasta não
>   aparece, e a checagem de 130 não rodava: a cópia falhava no primeiro arquivo fundo ("MoveFile failed; code 3") e
>   desfazia tudo. O `PrepareToInstall` repete a checagem: pasta de 190 caracteres recusada antes de copiar, código 7
>   e a mensagem no log. A importação recusa a pasta de dados acima de 100 antes de qualquer trabalho.
>   **O "caminho de 200 caracteres até a tela de título" da W4 não existe hoje:** sem a junction da W1 item 4, o
>   pacote fica limitado a 130 e os dados a 100. A junction ASCII da W3 já tem o mecanismo; estendê-la a caminhos
>   longos (dados acima de 100) fica como sugestão, e o jogo em si também lê a pasta de dados.

Do mais barato ao mais completo:

1. **Medir de onde vem a profundidade.** Um script sobre o stage do pacote e sobre uma árvore de build lista os 50
   caminhos mais longos, relativos à raiz. Os suspeitos comuns são:
   - `usr/share/icons/Adwaita/...`, locales e docs do MSYS2;
   - `site-packages` do Python e `__pycache__`;
   - testes e `third_party` do SDK;
   - os `CMakeFiles/<alvo>.dir/<caminho da fonte>.obj` do CMake.
2. **Cortar o que é fundo e não é necessário.** No `build_windows_package.py`: ícones simbólicos e escalonáveis que
   o launcher não usa, locales fora de en/ja/pt, documentação, testes e `__pycache__` do MSYS2 e do SDK. Cada
   diretório removido baixa o limite de 124 e encolhe o zip. Valide abrindo o launcher e fazendo um build completo.
3. **Encurtar os caminhos do build.**
   - Nomes curtos para os diretórios de trabalho dentro da pasta de dados (`b/`, `s/`, em vez de nomes descritivos).
   - `CMAKE_OBJECT_PATH_MAX` e, nos chunks gerados, nomes curtos de alvo e de fonte.
   - O objetivo é que os 155 caracteres abaixo da pasta de dados caiam para menos de 100. Com isso, um usuário com
     nome longo em `C:\Users\...` deixa de ser problema.
4. **Junction automática quando o caminho continuar longo.** O launcher cria, sem precisar de administrador
   (`mklink /J`), um atalho curto como `%LOCALAPPDATA%\bwr\p` para a pasta do pacote e `...\bwr\d` para a de dados,
   e roda o importer e o build por ele. Os arquivos continuam onde estão.
   - **Atenção:** o `packaging/importer.py` e o `launcher.py` usam `Path.resolve()`, que no Windows segue junctions
     e devolveria o caminho longo. Nesses pontos, use `Path.absolute()` no Windows.
   - O CMake e o GCC também podem resolver o caminho. Teste um build inteiro com o pacote numa pasta de 200
     caracteres.
5. **Não dá para depender** do `LongPathsEnabled` do registro: precisa de administrador, e o GCC do MSYS2 não declara
   `longPathAware` no manifesto.

**Junto com isso, contra uso errado:**

- **Rodar de dentro do zip.** O `.cmd` verifica se `usr\bin\python.exe` existe ao lado dele. Se não existir, ou se o
  caminho contiver `\Temp\` com `.zip`, ele mostra uma caixa de mensagem ("extraia o zip primeiro") em vez de falhar
  em silêncio.
- **A extração do próprio Explorer também para em 260 caracteres**, às vezes com um erro genérico. Enquanto não
  houver instalador, a página de release deve recomendar o 7-Zip ou dizer qual mensagem de erro esperar. Com o
  instalador, o problema some.

### W2: os avisos por falta de assinatura

1. **Assinar o que é distribuído:** o instalador, o executável do launcher e os `.exe` e `.dll` próprios do pacote.
   Opções a comparar (confira preços e se aceitam desenvolvedor individual no Brasil, porque isso muda):
   - **SignPath Foundation:** gratuito para projetos open source, assina a partir de CI (GitHub Actions). Exige que
     o build do pacote rode no CI.
   - **Azure Trusted Signing:** assinatura mensal barata, com validação de identidade.
   - **Certificado Open Source da Certum:** anual, de baixo custo, para desenvolvedor individual.

   Mesmo com assinatura, um certificado novo começa sem reputação no SmartScreen. Os avisos diminuem conforme os
   downloads se acumulam, e o certificado precisa ser o mesmo em todas as versões.
2. **Trocar o `.cmd` por um executável pequeno**, que o roadmap já prevê. Um `.cmd` baixado da internet sempre
   provoca o aviso, e um `.exe` assinado acumula reputação. De quebra, some o risco de flash de console.
3. **O jogo compilado na máquina do jogador não pode ser assinado com o seu certificado**, porque a chave privada não
   pode ir no pacote. Por isso o bloqueio do Smart App Control pode voltar. Há duas saídas:
   - **Testar** se o Smart App Control aceita um `.exe` hospedeiro **assinado e distribuído por você** que carrega o
     código do jogo compilado localmente como DLL (o mesmo desenho do infamous2: engine pronta mais
     `Infamous2Game.dll`). Não sei se o Smart App Control libera DLLs não assinadas nesse caso, então isso precisa ser
     testado numa máquina com ele em modo de bloqueio antes de mudar o build.
   - **Documentar** como hoje, se o teste falhar.
4. **Falsos positivos do Defender:** envie o pacote e uma build de exemplo do `game-runner.exe` pelo formulário de
   envio de arquivos da Microsoft, a cada versão.
5. **Lentidão do build com o Defender.**
   - Medir o tempo do build com e sem a exclusão da pasta de dados.
   - Documentar o **Dev Drive** do Windows 11 (ReFS com antivírus em modo de desempenho) como opção para quem quiser.
   - Não pedir exclusão por padrão: precisa de administrador e reduz a segurança do usuário.
   - Menos arquivos intermediários também ajudam, por exemplo agrupar os chunks pequenos.

### W3: o Windows 10 sem teste

1. **Matriz mínima de teste:**

   | Sistema | O que cobre |
   |---|---|
   | Windows 10 22H2, instalação limpa | o caso principal |
   | Windows 10 LTSC 2021 | sistemas enxutos, sem a Store |
   | Windows 11 24H2 | o que já funciona, como referência |

2. **Em máquina virtual** dá para testar: extração, launcher (GTK 4), download do RPCS3, importação do disco, build
   completo e a tela da checagem gráfica.
   - O GTK 4 pode falhar sem GPU na VM. Teste `GSK_RENDERER=cairo` como alternativa e, se funcionar, deixe o launcher
     cair nele sozinho.
   - O jogo em si precisa de Vulkan, então precisa de hardware real ou passthrough de GPU.
3. **Casos de caminho que valem nos dois Windows:**
   - nome de usuário com acento ou com espaço (`C:\Users\João Silva`);
   - nome de usuário longo, perto do limite de 100 da pasta de dados;
   - pasta Documentos ou Área de Trabalho redirecionada para o OneDrive;
   - pacote numa unidade diferente de `C:`.
4. **Pedir testes à comunidade.** Um modelo de issue "Teste no Windows" pede a versão do Windows, a CPU, a GPU com
   driver, o caminho do pacote e da pasta de dados (com o nome de usuário ocultado) e os quatro logs (`import.log`,
   `build.log`, `graphics.log`, `game.log`).

### W4: validar a 0.6.1

Antes de remover "Windows 10 needs testing" das notas de versão:

- instalação limpa com o instalador nos três sistemas da matriz, sem administrador;
- o caminho de 200 caracteres (W1, item 4) até a tela de título;
- o zip aberto sem extrair, mostrando a mensagem certa;
- uma atualização sobre a 0.6.0, com os saves mantidos;
- SmartScreen e Smart App Control com o pacote baixado pelo navegador, anotando o que cada sistema mostra.

---

## Parte 10: atualizações sem recompilar tudo (U1 a U6)

### Por que o jogador sempre compila uma vez

**A primeira compilação não pode sumir, e o motivo é legal, não técnico.** O jogo compilado é o código do EBOOT
traduzido para C e depois para código de máquina: uma obra derivada do jogo. A 0.2.0 trazia esse executável pronto e
por isso não pôde ser publicada (`docs/APPIMAGE.md`, "Builds on the player's computer in 0.3.0"). Compilar na máquina
do jogador, a partir do disco dele, é o que permite publicar o projeto.

As alternativas esbarram no mesmo ponto:

- **Patch binário** (xdelta) do EBOOT para o executável: os dois quase não têm bytes em comum, então o patch conteria
  o jogo traduzido inteiro. É distribuir o código do mesmo jeito.
- **Compilar num servidor** e devolver ao jogador: o projeto passaria a receber EBOOTs e a distribuir o jogo
  compilado, além de pagar o servidor. Descartado.
- **A engine pronta (S3)** diminui o pacote, mas quase não muda o tempo: os 84 arquivos PPU traduzidos são a maior
  parte da compilação, e eles continuam sendo compilados pelo jogador.

**O objetivo da trilha U é outro: compilar uma vez só, e mais rápido.** Na instalação o jogador compila (12 min com
4 jobs no Linux e cerca de 40 min com 2 jobs no Windows, no Ryzen 5 4600H, medido em 17 e 18/11), e depois quase
nunca mais. Por isso a trilha U entra **na 0.6.1**, junto com a do Windows, e não depois.

**Exemplo real.** O `90a666c` só mudou documentação, mas ela vai dentro dos pacotes e entra no hash; quem atualizar da
0.6.0 para uma versão com esse commit vai recompilar tudo. Depois da U1, uma mudança assim não recompila nada.

### Como está na v0.6.0 (`packaging/importer.py`)

O jogo compilado só é reaproveitado se o `runner/build.json` for **idêntico** ao `build_identity()`. Esse valor junta:

- `BUILD_RECIPE` (hoje, 3);
- **a versão do pacote**;
- o commit do SDK;
- o SHA-256 do EBOOT;
- **o hash de todos os arquivos em `usr/share/battride/port`**;
- a identidade da CPU;
- se existe PGO.

Se qualquer um deles mudar, o `build_runner()` faz quatro coisas:

1. cria uma pasta de trabalho nova, com nome aleatório (`scratch_name('.b-')`);
2. copia a árvore do port inteira;
3. roda o `generate.py`, que traduz de novo os 84 arquivos PPU e os programas SPU;
4. configura o CMake e compila tudo.

No fim, `finally: shutil.rmtree(work)` apaga a pasta de build. Não há build incremental nem ccache.

**O hash cobre mais do que o binário usa.** A árvore copiada é **todo** o `PUBLIC_FILES.txt` (`build_windows_package.py`
linha 84, e o mesmo no `build_appimage.py`). Isso inclui `README.md`, `CREDITS.md`, `THIRD_PARTY_NOTICES.md`, todos
os `docs/*.md`, `tests/*`, `scripts/perf/*`, `scripts/release/*`, `packaging/launcher.py` e
`packaging/importer.py`. Corrigir um erro de digitação na documentação, ou só subir a versão, faz o jogador
recompilar por 15 a 60 minutos.

### U1: identidade só com o que afeta o binário (horas)

> **Feito em 19/11** (`packaging/importer.py`, `BUILD_RECIPE` 4). A identidade passou a ter `sources` (só os
> `BUILD_INPUTS`: `CMakeLists.txt`, `recompile.json`, `app.rc`, `include/`, `port/`, `shaders/`, `third_party/`,
> `scripts/build/`, `patches/ps3recomp/` e `packaging/linux/glslang-compat/`), `toolchain` (hash do
> `app/build-packages.txt` no Linux ou do `usr/toolchain/packages.json` no Windows), `game_libs` e `pgo` (hash dos
> perfis, não só se existem); a versão do pacote saiu. A lista fica no `importer.py`, que os dois pacotes usam, em vez
> de uma marca no `PUBLIC_FILES.txt`. Ao revisar apareceram dois buracos que a versão escondia: perfis retreinados e um
> toolchain novo não recompilariam o jogo; agora recompilam. Testes novos no `tests/test_importer.py`: docs, testes,
> launcher, importer e versão não mudam a identidade; `port/`, `include/`, `CMakeLists.txt`, `generate.py`, perfis e
> toolchain mudam; e todo caminho que o `CMakeLists.txt`, o `generate.py`, o `lift_audio_spu.py` e o
> `build_runner()` leem está nos `BUILD_INPUTS` (conferido tirando `include/` e `glslang-compat/` da lista: o teste
> falha nos dois). Falta a validação com pacotes reais (U5).

1. Trocar o `sources_sha256()` por uma lista explícita do que o CMake e o `generate.py` leem: `CMakeLists.txt`,
   `CMakePresets.json`, `recompile.json`, `config.toml`, `port/`, `include/`, `shaders/`, `third_party/`,
   `scripts/build/` e `patches/ps3recomp/`.
   - A lista fica num lugar só (por exemplo, uma marca `build:` no `PUBLIC_FILES.txt`), para não divergir entre o
     AppImage e o pacote Windows.
   - Um teste no `tests/test_publication.py` confirma que todo arquivo citado pelo `CMakeLists.txt` e pelo
     `generate.py` está na lista.
2. Tirar `package` (a versão) do `build_identity()`. Subir o `BUILD_RECIPE` quando a receita do build mudar.
3. Testes no `tests/test_importer.py`:
   - mudar um `.md`, um teste ou o `launcher.py` **não** muda a identidade;
   - mudar um arquivo de `port/` **muda**.
4. Na primeira atualização com essa regra, a identidade nova não vai bater com o `build.json` antigo, então haverá
   **um** rebuild. A nota de versão precisa dizer isso.

### U2: reaproveitar a tradução (cerca de 1 dia)

> **Feito em 19/11.** `scripts/build/generate.py --cache <pasta>` guarda uma cópia de `src/recomp/`, `spu/` e
> `analysis/regeneration/` em `<pasta>/gen-<chave>/` e a reaproveita quando a chave bate. A chave junta o EBOOT, as
> ferramentas do SDK (`tools/`), os patches do SDK, o `generate.py`, o `lift_audio_spu.py`, o `recompile.json`, os
> codecs do firmware e as versões do Python e do Capstone; o `--jobs` fica de fora. O importer passa
> `--cache <dados>/cache`. Fica só a entrada atual; as antigas são apagadas. Na reutilização, o único arquivo com o
> caminho da árvore (`spu/sources.cmake`) é reescrito para a pasta nova. Medido neste notebook: a tradução levou 86 s
> e a reutilização menos de 1 s; os arquivos saíram idênticos entre as duas, e iguais aos que o repositório gerou. O
> cache ocupa cerca de 600 MB na pasta de dados. Testes em `tests/test_generate.py`. Na prática a opção ficou no
> `generate.py` com o nome `--cache`, em vez do `--reuse` descrito abaixo.

5. Guardar o `src/recomp/`, o `spu/` e o `analysis/regeneration/` gerados em `<dados>/cache/gen-<chave>/`. A chave é
   o hash do EBOOT, do firmware usado no áudio, do commit do SDK, dos patches do SDK, do `generate.py`, do
   `lift_audio_spu.py` e das opções de geração.
6. Uma opção `--reuse <pasta>` no `generate.py`, que aceita sources que já existem só quando a chave gravada bate.
   Hoje ele se recusa a substituir `src/recomp/`, `spu/` e `analysis/regeneration/`.
7. Manter só a chave atual e apagar as antigas. Com isso, a etapa "Step 1 of 2: translating the game code" some das
   atualizações que não mexem na tradução.

### U3: compilação incremental com ccache (1–2 dias)

> **Feito em 19/11, sem ccache.** Testado primeiro com ccache: o 4.5 do Ubuntu 22.04 recusa `-fprofile-prefix-path`
> (`unsupported_compiler_option`), e o código do 4.14.1, que aceita a opção, procura o `.gcda` por um nome que não é
> o dos nossos perfis (sem o prefixo), então os 84 chunks PPU e os bridges C++ continuariam sem cache. No lugar dele:
> **a pasta de build fica entre builds e o ninja recompila só o que mudou.**
> - `<dados>/.build` (`.b` no Windows) com nome fixo; apagada quando muda qualquer coisa da identidade além das
>   fontes (receita, SDK, EBOOT, toolchain, CPU, perfis), gravada em `.build/base.json`.
> - `sync_tree()` copia a árvore do port regravando só os arquivos de conteúdo diferente (com a hora atual); os
>   iguais mantêm a hora, para o ninja não errar em nenhum dos dois sentidos.
> - Linux: o AppImage monta num caminho novo a cada execução e os compiladores anotam os próprios headers pelo
>   caminho real; o toolchain é copiado uma vez para `<dados>/.toolchain` (de novo só se mudar) e o build passa por
>   `<dados>/.appdir`, com links para essa cópia e para a montagem atual. Sem isso, o ninja recompilava o SDK e o
>   CMake quebrava o `#include_next <stdlib.h>` na segunda montagem.
> - Os fontes gerados saem da pasta de build no fim e voltam do cache da U2.
>
> Medido com três AppImages (A, B = A com um bridge alterado, C = B com o README alterado): A completo em 603 s; A
> de novo, 1 s, nada compilado; B, **4 s** (1 arquivo e o link); C, 1 s. Nenhuma das 43.385 dependências do ninja
> aponta para a montagem. Espaço a mais na pasta de dados: cerca de 1,4 GB (`.build` 242 MB, `cache` 601 MB,
> `.toolchain` 551 MB). O jogo de B não foi aberto; o Windows ainda não foi testado (sem cópia do toolchain lá,
> a pasta do pacote é fixa). Os itens 8, 10 e 11 abaixo (ccache, `namespace`, `max_size`) ficam sem efeito.

8. Distribuir o ccache no pacote Windows (há um pacote para o MSYS2 UCRT64) e no toolchain do AppImage. Ligar com
   `CMAKE_C_COMPILER_LAUNCHER` e `CMAKE_CXX_COMPILER_LAUNCHER`.
   - No PGO, o `pgo_relpaths.py` já é launcher. Encadeie os dois (ccache chamando o `pgo_relpaths.py`, ou o contrário)
     e confira que a reescrita de caminhos continua valendo.
9. **Pasta de trabalho com nome fixo** (`<dados>/.b/`) em vez de aleatório, mais `CCACHE_BASEDIR=<dados>`, para os
   caminhos baterem entre builds.
10. **Separar o cache pela CPU.** Como o build usa `-march=native`, o ccache vê a mesma linha de comando em CPUs
    diferentes. Use o `namespace` do ccache (4.8+) ou um diretório por hash do `cpu_identity()`. Sem isso, quem mover
    a pasta de dados para outro PC pode receber objetos compilados para a CPU errada.
11. Limitar o tamanho (`max_size`, por exemplo 3 GB). O launcher mostra o espaço ocupado e tem um botão "Limpar cache
    do build". O cache não entra na checagem de 4 GB livres antes do build.
12. **A identidade continua decidindo se recompila.** O ccache só faz a recompilação ser rápida. Se o cache for
    apagado, o build volta a ser completo e o resultado é o mesmo.

### U4: política dos perfis de PGO

> **Script feito em 19/11:** `scripts/release/compare_profiles.py <anterior> <novo>` aceita a pasta dos perfis, um
> stage ou um AppImage extraído, e sai com 1 e a lista dos arquivos quando os perfis mudam. Rode antes de cada
> release; a regra abaixo continua valendo.

13. Com `-fprofile-use`, o ccache inclui o perfil no hash. Se os perfis forem retreinados a cada versão, os 84
    chunks PPU (a maior parte do tempo) recompilam sempre.
14. A regra: **retreinar só quando o código traduzido mudar** (lifter, headers que entram nos chunks PPU, flags dos
    chunks, versão do GCC). Nas outras versões, distribuir os mesmos arquivos de perfil, byte a byte.
    - Um script de release compara o hash dos perfis com os da versão anterior e avisa se mudaram sem motivo.
15. As fases 1 a 5, a M3 e a M4 deste plano mudam o codegen. Agrupe essas mudanças em versões que já exigiriam
    retreinar, em vez de espalhá-las por várias versões.

### U5: validar

> **Adiado para a montagem final da 0.6.1 (02/12).** No Linux, os cenários "só documentação" e "um bridge" já foram
> medidos com três AppImages na U3 (1 s e 4 s). Faltam o item 17 (executável incremental contra limpo), o 18 (outra
> CPU), abrir o jogo do build incremental e tudo no Windows. Precisa de um AppImage novo (contêiner
> `battride-build:ubuntu22.04`, `7zz` e `runtime-x86_64` oficiais, que não estão mais nesta máquina) e do ISO; o mesmo
> AppImage serve para conferir a L1 no libadwaita 1.1.
>
> **Windows, 03/12** (pacote 0.6.1 instalado em `C:\Teste João Silva\Jogo Ação`, dados em `...\Dados 2`, 3 jobs,
> `build_runner` chamado como o launcher):
>
> - **Só documentação, testes, launcher e versão** (`README.md`, um teste, `launcher.py`, `package.json` 0.6.1 →
>   0.6.2): **0 s**, "Using the game already built on this computer".
> - **Um bridge** (`vulkan_bridge.c`): **11 s** no total; a tradução veio do cache, e o ninja refez 1 objeto, a
>   biblioteca do runtime e o link. Build completo na mesma máquina: 18–20 min.
> - **Item 17:** o executável incremental e o de um build limpo (pasta `.b` apagada, mesmas entradas) têm o mesmo
>   tamanho e diferem em 7 bytes: o carimbo e o checksum do cabeçalho PE e um `__DATE__ __TIME__` no `.rdata`. O
>   jogo do incremental rodou 90 s: 5.160 quadros a ~16,6 ms, nenhuma função faltando.
> - **Item 18** (CPU simulada no `cpu_identity`): o executável pronto é recusado e o `base.json` difere em `cpu`,
>   então a pasta de build recomeça. Não foi feito com outra máquina de verdade.
> - **Dois bugs achados e corrigidos** no caminho (W3 acima): a junction duplicada por `/` e `\` (`6e31eec`) e o
>   configure que falhava depois de a pasta mudar de lugar (`3c9b0dd`).
>
> Falta no Linux: o item 17 e abrir o jogo do incremental, com o AppImage novo.

16. Medir em três cenários, nos dois sistemas (AppImage no Linux e pacote no Windows):

    | O que mudou entre as versões | Hoje | Esperado |
    |---|---|---|
    | Só documentação, testes ou launcher | 15–60 min | **0** (nada recompila) |
    | Um bridge em `port/` (por exemplo `vulkan_bridge.c`) | 15–60 min | **alguns minutos** (só esses arquivos mais o link de cerca de 90 MB) |
    | Lifter, headers PPU, flags ou perfis | 15–60 min | 15–60 min (inevitável) |

17. Conferir que o executável incremental é idêntico ao de um build limpo com as mesmas entradas, ou ao menos que o
    `bench_combat.py` dá o mesmo resultado.
18. Conferir que mover a pasta de dados para outro PC (outra CPU) recompila e não usa o cache da CPU anterior.

Os tempos esperados são estimativas e ainda não foram medidos.

### U6: primeira compilação mais curta, com `-O1` no código frio (1–2 dias) [precisa medir]

> **Adotado em 02/12: `-O1` nos chunks frios por padrão (`PORT_PPU_COLD_OPT`; vazio volta ao `-O2`).**
>
> - **Quente e frio:** `PORT_PROFILE` nas 12 missões do Free Mission (edição normal, 90 s de luta cada). Uma função
>   é quente se passa de 0,01% da thread principal em alguma missão: 736 funções (`recompile.json`,
>   `chunk_anchors.hot`), em 31 chunks; os outros 53 nunca passam de 0,05% numa missão e somam no máximo 0,06%.
>   Os nomes da Premium (735) foram achados pelo corpo das funções, com os números ignorados: mesmo endereço,
>   +0x1880, +0x1878, ou o igual mais perto; sete por semelhança (94–99,8%); uma (0,021%) ficou sem par. Na Premium
>   são os mesmos 31 chunks quentes, e 86 frios. O `generate.py` grava `PORT_CHUNKS_HOT`; o CMake põe a opção nos
>   chunks fora dela e fora dos que o port ajusta.
> - **Tempo de compilação** (um job, `.ninja_log`): os 53 frios caem de 898 s para 627 s com `-O1` (30% menos); o
>   código traduzido inteiro, de 2.735 s para 2.464 s, **10% (271 s)**. Isolados, dois chunks frios deram `-O1` 58% e
>   `-Og` 30% do tempo do `-O2` (044: 76, 44 e 22 s; 035: 59, 34 e 18 s). Executável 1,8 MB maior.
> - **Fps** (STG02, cinco rodadas intercaladas, sem PGO): pior 5 s 53,24 (`-O2`) contra 53,16 (`-O1`), média 57,9
>   contra 58,2: **empate**.
>
> - **Premium:** os 86 frios caem de 1.396 s para 982 s; o código traduzido inteiro, de 3.253 s para 2.840 s (13%).
>   Compila e passa nos testes sem jogo. Jogada na STG02 com a opção (120 s de luta): terminou normal, nenhum
>   aviso novo no log, som em toda a luta (fora os 32 s da abertura). O fps da Premium não foi medido.
>
> Não testado: outras fases além das 12 missões e da STG02. A opção muda o codegen dos frios: o PGO precisa ser
> retreinado na montagem (U4).

A U1 a U5 cuidam das atualizações; esta ataca a primeira instalação. Quase todo o tempo está nos 84 arquivos PPU
traduzidos, compilados com `-O2`, mas o profile mostra que o tempo de CPU do jogo se concentra em poucos chunks (015,
021 e 029 somam boa parte do `runTaskMain`, Parte 2).

19. **Medir onde vai o tempo de compilação:** o `.ninja_log` de um build completo dá o tempo de cada objeto. Listar os
    chunks PPU por tempo de compilação ao lado da fração de tempo de CPU que cada um tem no `PORT_PROFILE` da STG02.
20. **Usar os perfis de PGO para separar quente e frio.** Um chunk cujas funções somam quase zero de contagem no
    `.gcda` é frio. O CMake compila os frios com `-O1` (ou `-Og`) e os quentes com `-O2`, por uma lista gerada a
    partir dos perfis e distribuída junto com eles (`usr/share/battride/pgo/`), sem código do jogo.
21. **Regra de adoção:** a mesma da Parte 3, com três pares intercalados no `bench_combat.py`, mais o tempo total do
    build. A mudança só entra se o fps não piorar.
22. **Cuidado com os dados de cobertura:** o treino só passa pelo início do jogo (menus, tutorial e STG02). Um chunk
    frio no treino pode ser quente em outra fase. Validar também o primeiro estágio de cada capítulo da Chronicle com
    o save de história completa, como na 0.5.2.
23. Mudar as flags de um chunk muda o codegen, então os perfis precisam ser retreinados (U4).

O ganho em minutos depende da medição do item 19: se os chunks frios forem a maioria do tempo de compilação, o
`-O1` pode cortar boa parte dele. Nada foi medido ainda.

---

## Parte 11: tamanho dos pacotes (S1 a S3)

### Como está

| | infamous2 v0.6.3 | Battride v0.6.0 |
|---|---|---|
| Windows | `Setup.exe` de 139 KB, que baixa cerca de 50 MB | zip de **707 MB** |
| Linux | zip de 36 MB | AppImage de **235 MB** |
| Fontes de terceiros na release | — | 1,2 GB (Linux) e 2,1 GB (Windows, em duas partes) |

**Por que o infamous2 é pequeno:**

- **A engine vem pronta**, sem código do jogo: `Infamous2-engine-win-x64.zip`, 3,7 MB, com o executável e o
  `SDL2.dll`.
- **O jogador compila só o código traduzido**, como um módulo (`Infamous2Game.dll` ou `.so`). O módulo é compilado em
  modo freestanding (`/X /NODEFAULTLIB` e um header de prelúdio próprio), sem biblioteca C nem headers do Windows.
- **O toolchain é mínimo:** `clang.exe`, `lld.exe`, `llvm-profdata` e 177 headers de intrínsecos (33 MB compactado),
  mais o Python embutido (11 MB). O manifesto `tools/slim_assets.json` lista cada peça com tamanho e SHA-256.

**Por que o Battride é grande.** O `BUNDLE` em `scripts/release/build_windows_package.py` leva estes pacotes do MSYS2
UCRT64, e o pacman puxa todas as dependências deles:

| Item | Por que está lá |
|---|---|
| `gcc` **e** `clang` + `lld` + `binutils` | dois compiladores completos (clang para C, GCC para C++) |
| `cmake`, `ninja`, `pkgconf`, `SDL2`, `vulkan-headers`, `glslang`, `spirv-tools` | o jogador compila o runtime e os bridges inteiros, não só o código do jogo |
| `gtk4`, `libadwaita`, `adwaita-icon-theme`, `python-gobject` | o launcher. No Windows o GTK arrasta cairo, pango, harfbuzz, ICU, librsvg e outros |
| `ffmpeg` | o FFmpeg completo, com todos os codecs e as bibliotecas deles. Os vídeos PAMF (`sail_decoder.hpp`) só precisam do demuxer `mpeg` e de poucos decodificadores |
| `python`, `python-capstone`, `python-pycryptodome` | o lifter e a importação do disco |

Os tarballs de fontes existem para cumprir as licenças dos binários de terceiros e encolhem junto com o pacote.

### S1: cortar o pacote atual, sem mudar o design (dias)

> **Medido no AppImage 0.6.0 (02/12; 800 MB descompactado, 235 MB o arquivo).** `usr/toolchain` 539 MB, `usr/lib`
> 212 MB, `share` 31 MB, `bin` 9 MB. O `ffmpeg`/`ffprobe` do Ubuntu puxam 175 bibliotecas de `usr/lib` (197 MB);
> **100 delas, 123 MB, só eles usam** (x265 16 MB, codec2 15, libavcodec 15, lapack 8, aom 5, a voz do flite em quatro
> arquivos de 4–5 MB, vpx, gfortran, gnutls...). O resto do `usr/lib` (89 MB) é do launcher e do Python.
>
> **O que o jogo pede do FFmpeg** (`sail_decoder.hpp`, só vídeo, `-an`): o disco tem um filme,
> `movie/TAISEN_130220.pam`, H.264 High 1280×720 a 29,97 em MPEG-PS, 135 s. Bastam o demuxer `mpegps`, o parser e o
> decodificador `h264`, o `swscale` para `rgba`/`argb`/`uyvy422`/`yuyv422`, o muxer `rawvideo` e os protocolos `file`
> e `pipe`, e o `ffprobe` com o mesmo demuxer. Nada disso exige `--enable-gpl`.
>
> **Bug achado e corrigido (`5409d94`):** o port chamava o FFmpeg com `-fps_mode`, que só existe a partir do 5.1;
> o AppImage leva o 4.4 do Ubuntu 22.04, que recusa a opção, então o filme não abria no AppImage desde a 0.5.0 (no
> Windows o FFmpeg do MSYS2 é novo). O 7+ não tem mais o `-vsync`. Sem nenhuma das duas o `rawvideo`, que não tem
> tempo, já passa todos os quadros: o filme inteiro saiu com o mesmo SHA-1 no 4.4 e no 9.0, com e sem a opção.
>
> **FFmpeg mínimo feito (02/12).** `scripts/release/build_ffmpeg.sh <tarball> <pasta>`: FFmpeg 9.0.3 oficial
> (assinatura conferida com a chave de lançamento, `FCF9 86EA … D676 58D8`), LGPL, estático, só com o demuxer
> `mpegps` e o `h264` (sem ele o `mpegps` não descobre o codec do fluxo privado), o parser e o decodificador `h264`,
> o `swscale` com os filtros que o `-pix_fmt` insere, o muxer `rawvideo` e os protocolos `file` e `pipe`. Compilado no
> contêiner Ubuntu 22.04 em cerca de um minuto, sem `nasm` (o contêiner não tem): `ffmpeg` 3,4 MB e `ffprobe` 3,2 MB,
> que dependem só da libc e da libm. Conferido com as chamadas exatas do port: `ffprobe` dá 1280×720 a 29,97 como o
> do sistema; `argb`, `uyvy422` e `yuyv422` saem idênticos ao FFmpeg do sistema; `rgba` difere no arredondamento
> da conversão de cor (até 3 de 255 em 2% dos bytes, 0,1% contra o modo exato do sistema). O filme inteiro (4.076
> quadros) decodifica em 23,5 s, 5,8 vezes o tempo real, com um terço a mais de CPU que o do sistema com assembly.
> `build_appimage.py --ffmpeg-dir` usa esses binários (e leva a licença e o `BUILDINFO`), e o `collect_sources.py`
> baixa o mesmo tarball, pelo SHA-256 do `BUILDINFO`, para as fontes da release. O FFmpeg do Ubuntu e as 100
> bibliotecas que só ele usa somam uns 54 MB compactados (gzip, estimativa); o mínimo, 2,5 MB: o AppImage deve cair
> de 235 para cerca de 185 MB.
>
> **Falta:** montar o AppImage com `--ffmpeg-dir` (na montagem final) e ver o filme e o som nele; no Windows, compilar
> com o mesmo script no MSYS2 e passar ao `--ffmpeg-dir` que o `build_windows_package.py` já tem.

1. **Medir antes de cortar.** Um script em `scripts/release/` soma o tamanho instalado por pacote do MSYS2
   (`pacman -Qi`, "Installed Size", com as dependências atribuídas a quem as puxou) e por diretório do stage. Rodar
   o mesmo no AppImage. A ordem dos itens abaixo depende desse resultado.
2. **Um FFmpeg mínimo.**
   - Compilar um `ffmpeg.exe` estático só com o demuxer `mpeg`, os decodificadores de vídeo e áudio que os PAMF do
     jogo usam, `rawvideo` e `pcm`, e as saídas que o `sail_decoder.hpp` lê.
   - Listar os codecs reais com `ffprobe` sobre os PAMF do disco antes de escolher.
   - O script de build do FFmpeg vai para `scripts/release/` e as fontes para o tarball de fontes (LGPL, sem
     `--enable-gpl`, se nenhum decodificador exigir).
   - **Testar:** o filme de abertura e as cutscenes da STG02, com som sincronizado.
   - É provavelmente o maior corte.
3. **Um compilador só.**
   - Os perfis de PGO são do GCC, então tente compilar o C com GCC também e tire `clang`, `lld` e as bibliotecas
     do LLVM.
   - Antes, descubra por que o C usa clang hoje (alguma extensão que o SDK exige?). Medir o desempenho depois, porque
     a parte em C do runtime muda de compilador.
   - Se o clang for indispensável, o caminho oposto (clang em tudo) só vale junto com a fase 5 do plano, por causa
     do PGO.
4. **Launcher leve no Windows.**
   - Trocar GTK 4, libadwaita e PyGObject por tkinter (vem com o Python) ou por um executável nativo pequeno. Isso
     combina com o `.exe` assinado da W2.
   - A lógica do `packaging/importer.py` fica igual: só a interface muda.
   - No AppImage, avaliar usar o GTK 4 do sistema quando ele existir. Precisa ser testado nas distribuições da
     tabela de requisitos.
5. **Limpar o resto:** tirar `test/`, `idlelib`, `ensurepip` e `__pycache__` do Python; docs, testes e `third_party`
   do SDK que o build não lê; ícones que o launcher não mostra; executáveis do MSYS2 que nada chama. Isso também
   ajuda no limite de 260 caracteres da W1.
6. **Compressão melhor:** o zip usa `-mx=5` (deflate). O instalador Inno Setup da 0.6.1, com LZMA2 sólido, já sai
   menor com o mesmo conteúdo. Mantenha o zip, mas compare os dois tamanhos.
7. **Validar cada corte** com o build completo e a STG02 nos dois sistemas. Um script de release confere que todo
   executável chamado pelo `importer.py`, pelo CMake e pelo `generate.py` está no pacote.

### S2: baixar sob demanda, como o `Setup.exe` (cerca de 1 semana)

8. **Um manifesto por release** (como o `slim_assets.json`), com cada componente, versão, tamanho, SHA-256 e para
   onde ele vai: toolchain, Python, FFmpeg, launcher e port.
9. **Cada componente vira um asset da release.** O launcher pequeno baixa só o que falta ou mudou e confere o
   SHA-256 antes de usar.
10. **Componentes que não mudaram ficam na máquina.** Uma atualização que só mexe no port baixa alguns MB. Junto com
    a trilha U (build incremental), atualizar fica barato em download e em tempo.
11. **Sem internet:** um pacote completo continua disponível, para quem quiser instalar offline.
12. **Licenças:** os componentes continuam vindo de versões fixadas, com as fontes correspondentes na release.

### S3: engine pronta mais módulo do jogo, o modelo do infamous2 (semanas)

13. **O que muda:** o runtime, os bridges, o SDK, SDL2, glslang e o backend Vulkan vão compilados na release, sem
    código do jogo. O jogador compila só o PPU e o SPU gerados como DLL ou `.so`, com headers mínimos. CMake, Ninja,
    SDL2 de desenvolvimento, headers do Vulkan e a sysroot completa saem do pacote.
14. **Custos reais:**
    - os fast paths que hoje dependem do linker (`store_wrap.c` via `--wrap`, o `port_ppu_memory.h` e os globais como
      `vm_base` e `port_ppu_store_end`) passam a cruzar a fronteira entre DLL e executável. Isso cria uma indireção
      extra e **conflita com a M3** (base da memória como constante). Uma saída é o módulo receber, na carga, um bloco
      de ponteiros e constantes que ele guarda em globais próprios;
    - a engine não pode usar `-march=native`: distribua variantes `x86-64-v2` e `x86-64-v3` e deixe o `-march=native`
      só para o código do jogo, onde ele pesa;
    - a ABI entre engine e módulo precisa de versão e de uma checagem de layout na carga (como o `"abi": 2` e o
      `layout` do manifesto do infamous2);
    - o PGO passa a ter duas partes: a da engine, treinada por você e já aplicada no binário distribuído, e a do
      módulo, que continua como hoje.
15. **Ordem:** só depois das fases 1 a 3 e da M3, porque elas mudam justamente o acesso à memória que atravessaria
    a fronteira. Medir o `busy_ms` (F1) antes e depois: a separação não pode custar desempenho.

### O que esperar

- **S1** deve cortar boa parte dos 707 MB, mas o tamanho final depende da medição do item 1.
- **S2** muda pouco a primeira instalação e muito as atualizações.
- **S1 a S3 juntos** chegam perto dos cerca de 50 MB do infamous2.

Esses números são estimativas: nada foi medido no pacote do Battride.

---

## Parte 12: interface do launcher (L1)

### Como está na v0.6.0 (`packaging/launcher.py`)

As cinco páginas (Game, Settings, Keyboard, Controller e Log) ficam num `Adw.ViewStack`. A troca entre elas é feita
por abas no cabeçalho (`Adw.ViewSwitcherTitle`) e, quando a janela fica estreita, por uma barra embaixo
(`Adw.ViewSwitcherBar`). O botão **Install & Play** e o de créditos ficam no cabeçalho, e a barra de progresso com a
última mensagem fica embaixo de todas as páginas.

### L1: páginas numa sidebar à esquerda (cerca de 1 dia)

> **Feito em 02/12, no launcher GTK** (decidido: GTK no Linux e no Windows por ora; a S1.4 fica para depois da
> medição de tamanho, com esta sidebar como modelo). `Gtk.Stack` com uma `Gtk.ListBox` `navigation-sidebar` (ícone e
> nome de cada página) num `Adw.Leaflet`; o cabeçalho mostra o nome da página aberta e, com a janela estreita, um
> botão de voltar. Install & Play, créditos e a barra de progresso ficaram onde estavam. A linha do Log ganha um
> aviso quando o jogo sai com código diferente de 0 ou a instalação falha enquanto outra página está aberta; some ao
> abrir o Log. `--page` e a página inicial `game` continuam. O aviso de obsoleto do `Adw.Leaflet` (desde o 1.4) é
> filtrado: o mínimo do AppImage é o 1.1. Janela continua 880 × 780: Settings e Keyboard cabem sem rolagem horizontal.
>
> **Conferido** (libadwaita do sistema, com a pasta `app/` do AppImage 0.6.0 e configurações temporárias): as cinco
> páginas pela opção `--page`, janela de 420 px (só a página e o botão de voltar), o aviso do Log, tema escuro e claro;
> testes sem jogo passam. **Falta:** rodar no libadwaita 1.1 (AppImage) e no pacote do Windows, navegar com Tab e
> setas, trocar de página durante uma importação, e as capturas do README (`docs/images/launcher.png` é citada mas
> nunca foi publicada; imagens não estão no `PUBLIC_FILES.txt`).
>
> **No pacote Windows, 03/12** (teclas mandadas pelo Windows, `SendKeys`, e capturas da janela): o Tab passa pelo
> Install & Play e entra na sidebar; as setas trocam de página (a seleção segue o foco) e o Enter ativa a linha;
> Shift+Tab volta ao botão. **Durante um build** (Install & Play com a pasta de build recomeçando, 268 arquivos):
> Log, Settings e Game abriram sem parar nada, a barra seguiu (98 → 117 → 151) e o log continuou chegando. O Stop
> pelo teclado encerrou o ninja e os compiladores, sem pasta temporária na pasta de dados. **Corrigido:** o Stop
> acendia o aviso da linha do Log como se fosse falha; agora só uma falha de verdade acende (`3c9b0dd`). Falta: o
> libadwaita 1.1 (AppImage) e as capturas do README.

Trocar as abas por uma **sidebar fixa à esquerda**, com ícone e nome de cada página, e o conteúdo da página à direita.

1. **Widgets compatíveis com o libadwaita 1.1**, o mínimo do AppImage (Ubuntu 22.04). O `Adw.NavigationSplitView` e
   o `Adw.OverlaySplitView` só existem a partir do 1.4, então não servem. Use:
   - um `Gtk.Stack` no lugar do `Adw.ViewStack`;
   - à esquerda, um `Gtk.ListBox` com a classe de estilo `navigation-sidebar`, uma linha por página (ícone e nome,
     os mesmos de hoje); ou o `Gtk.StackSidebar` do GTK 4.0, se o visual dele bastar;
   - os dois lados dentro de um `Adw.Leaflet` (existe desde o 1.0), que mostra só a página e um botão de voltar
     quando a janela fica estreita.
2. **O cabeçalho** perde as abas e mostra o nome da página aberta. **Install & Play** e o botão de créditos ficam
   onde estão. A barra de progresso continua embaixo do conteúdo, visível em qualquer página.
3. **A página Log** pode mostrar na sidebar um indicador (um ponto ou um contador) quando chega um erro enquanto o
   jogador está em outra página.
4. **Manter o que já existe:** a opção `--page` (usada pelos screenshots de teste), a página inicial `game` e a página
   aberta lembrada nas configurações, se for o caso.
5. **Tamanho da janela:** hoje 880 × 780. Com uma sidebar de cerca de 200 px, conferir se as páginas Settings e
   Keyboard cabem sem rolagem horizontal; aumentar a largura padrão se precisar.
6. **Windows:** o pacote usa o GTK e o libadwaita do MSYS2, que são mais novos, então o mesmo código serve. Se a S1.4
   (launcher leve no Windows, sem GTK) for adotada, a nova interface precisa repetir a sidebar. Decida a S1.4 antes
   de começar a L1, para não fazer a interface duas vezes.

### Validar

- As cinco páginas abrem pela sidebar e pela opção `--page`, no AppImage e no pacote Windows.
- Janela estreita: a sidebar recolhe e o botão de voltar aparece.
- Tema claro e escuro; teclado (Tab e setas) navega pela sidebar.
- Durante uma importação ou um build, trocar de página não interrompe a barra de progresso nem o log.
- Screenshots novos para o README e o `docs/APPIMAGE.md`.

---

## Parte 13: Premium TV Sound Edition, BLJS10219 (E1 a E5)

Pedida na [issue #3](https://github.com/robertoqimin/battride-war-recomp/issues/3): a edição que troca a trilha pelas
músicas originais dos seriados. Verificado em 20/11 com o disco (`Kamen Rider - Battride War - Premium TV Sound
Edition (Japan).iso`), descriptografado com o RPCS3 fixado.

### O que a comparação mostrou

- **Dados do disco:** dos 21.116 arquivos do BLJS10220, 21.112 são iguais byte a byte; mudam só `PS3_DISC.SFB`,
  `LIC.DAT`, `PARAM.SFO` (título BLJS10219) e `EBOOT.BIN`. A Premium acrescenta 98 arquivos (61 MB): 58 músicas em
  `sound/BGM/PREMIUM/` (`ORG_AGI_1.msf`...), no mesmo MSF/MP3 (`MSFC`, codec 7) da trilha normal, e a interface
  `ui/ptse/` e `seq/ui/ptse/` (tela de título e menu "Custom Soundtrack"). Os troféus são os mesmos (`NPWR04425_00`).
- **EBOOT descriptografado:** SHA-256 `72e1e4cb19f467358e6c25e8b09b6fb0c6a0f230f4ef8bd6427470fcbb4e01d8`, 336 bytes
  maior. O segmento de código tem 7.808 bytes a mais (`0x6897e8` → `0x68b668`), o de dados 0x150. **É o mesmo
  programa com cerca de 6 KB de código inserido no começo** (quase certamente o menu da trilha): o resto está deslocado
  em +6.272 bytes, e mais adiante +6.264, com os mesmos bytes.
- **O que o port ajustou à mão existe intacto, em outro endereço:**

  | | BLJS10220 | BLJS10219 |
  |---|---|---|
  | `func_004B5120` (busca nativa, `ppu_native.cpp`) | `0x004B5120` | `0x004B69A0` |
  | `func_003ABE20` (limitador, F1) | `0x003ABE20` | `0x003AD6A0` |
  | gancho do buffer gráfico (`generate.py`) | `0x0045BC64` | `0x0045D4E4` |
  | `memmove` nativo (`loader_bridge.cpp`) | `0x0036FA74` | `0x003712F4` |
  | `func_003C4148` (timebase), `func_005B2930`, `func_005C79B4` | | +6.272, +6.264, +6.264 |

- **Programas SPU:** os dois embutidos são idênticos (o registrado `615f0131…` e o da tarefa de áudio `e33837bb…`), então
  a tradução do áudio vale como está. O endereço SPU `0x00026E80` do `spu_interp_bridge.c` não muda.

### E1: um perfil por edição (cerca de 1 dia)

- O `recompile.json` passa a ter uma entrada por EBOOT: hash, título, número de chunks PPU e os endereços acima. O
  `generate.py` escolhe a entrada pelo hash do EBOOT e usa o endereço do gancho dela.
- `ppu_native.cpp`, `frame_limiter.cpp`, `port_ppu_native.h`, `port_frame_limiter.h` e o `memmove` do
  `loader_bridge.cpp` passam a receber o endereço por macro (definida pelo CMake a partir do perfil), em vez do nome
  fixo `func_004B5120` etc. O código nativo da busca não usa endereços do guest, só deslocamentos de estrutura:
  confirmar no `=check`.

> **Feito em 21/11.** O `recompile.json` tem uma lista `editions`, cada uma com título, hash, chunks esperados
> (`null` na Premium até a primeira tradução), gancho, `memmove` e `chunk_anchors`. Os endereços da Premium foram
> achados pelos bytes das funções no EBOOT dela, cada um com um acerto só: busca `0x004B69A0`, limitador `0x003AD6A0`,
> gancho `0x0045D4E4`, `memmove` `0x003712F4`, e os fast paths `0x0042EA08`, `0x004AAF60`, `0x005C922C`,
> `0x0052BDB8`. O `generate.py` escolhe a edição pelo hash e grava no `port_chunks.cmake` o título, os nomes
> `PORT_FN_NATIVE_LOOKUP` e `PORT_FN_FRAME_LIMITER` e o `PORT_GUEST_MEMMOVE`. O CMake passa esses valores por
> macro para `port_ppu_native.h`, `port_frame_limiter.h`, `ppu_native.cpp`, `frame_limiter.cpp` e
> `loader_bridge.cpp`. Sem o valor, eles não compilam (`#error`). O `pgo_train.py` aceita as duas edições; os pacotes
> continuam montados para a edição normal até a E3/E4. O `PORT_PPU_NATIVE=check` na Premium foi feito em 29/11 (STG02, 0 diferenças).

### E2: chunks achados pelo `generate.py` (meio dia)

Hoje o CMake fixa os chunks: 013 (limitador), 029 (busca nativa e `-O3`), 015/017/021/029/030 (fast paths de memória).
Com 6 KB a mais de código a divisão muda. O `generate.py` grava num `port_chunks.cmake` em que chunk ficou cada função
que o port ajusta, e os chunks quentes passam a ser definidos pelas funções que contêm, não pelo número. Vale também
para a edição normal: deixa o port mais robusto a qualquer mudança do lifter.

> **Feito em 21/11.** O `recompile.json` ganhou `chunk_anchors` (as funções que o port ajusta) e `arena_hook_return`.
> O `generate.py` acha em que chunk ficou cada uma e grava `src/recomp/port_chunks.cmake`; o gancho do buffer gráfico
> é procurado em todos os chunks (exige um acerto só). O CMake lê esse arquivo para o limitador, a busca nativa, o
> `-O3` e os fast paths de memória. Na edição normal os chunks saem os mesmos (013, 029, 015/017/021/029/030); build
> completo com `-j2` (mínimo de 7,8 GB livres) e 30 s de luta a 48,3 fps, como antes.

### E3: importer e dados (cerca de 1 dia)

- Dois manifestos de disco (ou um por título) e o importer reconhecendo os dois ISOs.
- O título BLJS10219 nos saves (`BLJS10219...`) e nos dados que o jogo instala; conferir no `PARAM.SFO` e no
  `cellGame` o nome da pasta de dados.
- O launcher mostra qual edição foi importada.

> **Feito em 22/11.** A lista de arquivos do disco normal continua indo inteira no pacote. A da Premium vai como
> diferença em relação a ela, em `packaging/discs/BLJS10219.json`, com 17 KB: 4 arquivos mudam
> (`PS3_DISC.SFB`, `LIC.DAT`, `PARAM.SFO`, `EBOOT.BIN`) e 98 são novos (58 músicas `.msf`). Ela é gerada pelo
> `scripts/release/disc_delta.py` e guarda o hash da lista base, que os dois montadores de pacote conferem. O
> `package.json` ganhou `editions`. O importer escolhe a edição pela listagem do ISO: a que tem todos os arquivos com
> os tamanhos certos. Se nenhuma bate, o erro fala da mais próxima. Ele grava o título no `import.json`. A identidade
> do build, o hash do EBOOT e os perfis de PGO seguem a edição importada; os perfis atuais são só da normal, então
> a Premium compila sem eles até a E4. A pasta de dados instalada é `BLJS10219DATA` na Premium. **Os saves não
> mudam:** o EBOOT da Premium também usa `BLJS10220` como prefixo de save, então as duas edições usam os mesmos
> saves. O título que o jogo vê vem do `PARAM.SFO` do disco (`cellGame_init_from_paramsfo`). O launcher lista as
> duas edições e mostra a importada antes de abrir o jogo. Testado com as listagens reais dos dois ISOs (7-Zip):
> cada um é reconhecido como a sua edição. Ainda não foi feita uma importação completa da Premium, com extração e
> descriptografia: fica para a E5, com a primeira tradução dela.

> **Primeira tradução da Premium (22/11).** Numa cópia separada (`git worktree`), o SDK fixado gera 117 chunks
> (a normal tem 84). O lifter divide o EBOOT da Premium em mais funções (19.376 contra 18.864) e passa parte dos
> dados do fim do `.text` como código; as funções do jogo saem equivalentes, só com outros endereços e offsets de
> TOC. O build completo com `-j2` levou 29 min, com no mínimo 6,4 GB livres. O CMake usou os endereços da Premium
> (busca `func_004B69A0`, limitador `func_003AD6A0`) nos mesmos números de chunk da normal. **Ela roda até a luta:**
> 50,8 fps em STG02 na GPU integrada, contra 46–48 da normal. Ela instala `BLJS10219DATA`, aceita o save da edição
> normal (conferido também no RPCS3, que vai para o vídeo e o menu com o mesmo save) e carrega
> `BGM/PREMIUM/PREMIUM.lst`. Uma tela branca depois dos logos era da montagem do teste: `PS3_GAME` era um link
> simbólico para fora da pasta do jogo, e o `sail_bridge.cpp` recusa um vídeo que resolva para fora da raiz
> (`path_from_uri`). O importer extrai arquivos reais, então o jogador não passa por isso. Fica para a E5 escolher
> as músicas no menu "Custom Soundtrack" e ouvi-las numa fase.

### E4: perfis de PGO (horas)

Os perfis são por chunk e por função: os da edição normal não casam com os chunks da Premium. Um segundo conjunto,
treinado do mesmo jeito (5 minutos), e o pacote escolhe pelo hash do EBOOT (o `profile.json` já registra o EBOOT).

> **Feito em 02/12, no Windows.** `pgo_train.py --data <pasta>` treina com o `game/`, `firmware/` e `gamedata/` de
> outra pasta; a Premium treinou no layout do importer (`C:\pgo061q`, 117 chunks): 2 sessões, 129 perfis. O `--pgo`
> dos dois scripts de pacote vale uma vez por edição: a base vai para `usr/share/battride/pgo`, as outras para
> `pgo-<title id>`, e `importer.Package.profiles()` escolhe pelo EBOOT do jogador. O pacote 0.6.1 leva os dois
> conjuntos (o mais fundo passa a 117 caracteres). Falta: um build de jogador da Premium com os perfis do pacote
> (precisa do ISO da Premium) e o AppImage (o script mudou igual, só compilado aqui).

### E5: testes (1 a 2 dias)

> **Primeira rodada, 02/12** (configuração padrão do jogador, save copiado; o som do jogo gravado com `AUDIO_WAV`).
>
> - **Menu "Custom Soundtrack"** (Opções e preparação da missão): abre com a playlist "PREMIUM TV SOUND" ativa e as
>   vazias; criar uma playlist (dramática ou simples), escolher uma música da lista PREMIUM TV SOUND para "normal" e a
>   prévia funcionam (a prévia abre `ORG_KUG_1.msf`, sem erro). A opção CUSTOM (músicas do HD) mostra a lista vazia e
>   volta sem travar. Nenhuma função do PS3 faltando no log.
> - **Missões 5 (STG02), 1 (STG04) e 3 (STG13), 120 s de luta, nas duas edições:** a Premium toca a música da série
>   no lugar do tema de chefe (missão 1: `PREMIUM/ORG_KRW_2` contra `BGM/MIS_EVENT_BATTLE_BOSS` na normal) e mantém
>   a do estágio nas outras situações (STG02 e STG13 iguais à normal). Antes, na Rider Road, tocou `ORG_BLD_1`.
> - **Som presente nas 6 partidas:** fora os ~32 s da abertura, nenhum segundo em silêncio, nenhum valor inválido
>   (NaN ou acima de 1,0); volume mediano 0,10–0,11 em todas, menos a missão 1 da Premium, 0,17 (a música cantada).
> - **Edição normal:** as mesmas músicas de estágio e o mesmo som; nenhuma regressão vista.
>
> **Segunda rodada, 02/12: playlist mudada e sessão de 30 minutos, num só boot da Premium.** Uma playlist nova
> ("dramática", "Kamen Rider Kuuga!" na situação normal) marcada como SET, depois a STG02 até 30 min de sessão
> (1.810 s): a STG02, que com a playlist de fábrica toca `MIS_STAGE_01`, tocou `PREMIUM/ORG_KUG_1`. O jogo seguiu vivo
> e em luta até o fim; 26 min de luta com som contínuo (volume mediano 0,17 a 0,20 por minuto). Os 96 s em silêncio
> são a abertura e a tela da playlist, que não tem música. Memória do processo no fim: 692 MB (só esse valor; a
> evolução não foi medida). No log, só os dois `cellMsgDialog Abort()` e o `cellSaveData` que aparecem em todas as
> partidas das duas edições.
>
> **E5 feito**, com a ressalva de que ninguém ouviu: a medida é o volume do som gravado e os arquivos abertos.

- O código novo do menu "Custom Soundtrack" nunca rodou no port: pode pedir HLE (por exemplo, leitura da lista de
  músicas) que ainda não existe.
- STG02 e o primeiro estágio de cada capítulo, com as músicas originais tocando; a sessão de 30 minutos.
- A edição normal sem regressão.

**Esforço total: 3 a 5 dias.** Não precisa de nada do jogo no repositório: o modelo continua o mesmo (o jogador compila
a partir do próprio disco). **É a prioridade da 0.6.1** (decidido em 21/11; Parte 14).

## Parte 14: ordem única de execução

**Prioridade (decidido em 23/11): a trilha nativa (Parte 15, N3 em diante) vem primeiro**, antes do que falta da
Premium (E4, E5) e das trilhas do Windows, atualizações, tamanho e launcher. A ordem dentro dela: passe nativo do 2D
(etapas 2 e 3), os outros efeitos do 2D e os passes de tela cheia, depois a cena 3D, sombras e pós-processamento.

**Prioridade (decidido em 21/11): a trilha da Premium TV Sound Edition vem primeiro**, antes das outras desta parte, e
entra na 0.6.1. Ela mexe no `recompile.json`, no `generate.py`, no CMake, no importer e nos arquivos nativos do port
(Parte 13). A E2 vem antes dos outros itens dela. A Fase 1 (registradores locais), que estava em andamento, fica parada
até a trilha terminar.

| # | Item | Resolve | Esforço |
|---|---|---|---|
| E-a | **E2**: chunks achados pelo `generate.py` | números de chunk fixos no CMake | meio dia |
| E-b | **E1**: um perfil por edição | os endereços fixos da busca, do limitador, do gancho e do `memmove` | cerca de 1 dia |
| E-c | **E3**: importer e dados | reconhecer o disco BLJS10219, saves e dados | cerca de 1 dia |
| E-d | **E4**: perfis de PGO da Premium | os perfis são por chunk | horas |
| E-e | **E5**: testes | o menu "Custom Soundtrack" e as músicas | 1–2 dias |

**Depois dela**, a ordem das outras trilhas:

| # | Fase | Ganho esperado | Esforço |
|---|---|---|---|
| 1 | ~~**Fase 0**: lifter vendorizado, switches desligados~~ adiada (19/11): o lifter gera outro programa (ver Fase 0) | (base) | 1–2 semanas; substituída pelo porte do passe na Fase 1 |
| 2 | **F1**: métrica `busy_ms` | (para medir) | cerca de 1 dia |
| 3 | **F2**: uncap e teste de velocidade | define se a F3 existe | 1–2 dias |
| 4 | **M3**: base constante (hidden, no-pie, endereço fixo) | 2–5% | horas a 2 dias |
| 5 | **M5**: timebase com `rdtsc` | 0%, ou 10%+ com HPET | horas |
| 6 | **G1**: anisotrópico | visual alto, custo quase nulo | horas |
| 7 | **Fase 1 / M4**: registradores locais | o maior, de 15% a 25% | 1–2 dias (port) ou 1–2 semanas (próprio) |
| 8 | **M8 e M9**: profiling do HLE e da espera pelo fence | define o próximo passo | cerca de 1 dia |
| 9 | **M1**: cache validado de `func_004B5120` | até ~10% | 2–3 dias |
| 10 | **Fase 2**: VMX e ponto flutuante | médio | 1–2 dias |
| 11 | **G2**: SMAA e nitidez | visual alto | 1–2 dias |
| 12 | **Fase 3**: stores e loads leves | alto (12–20% de memória) | 2–4 dias |
| 13 | **M2**: substituições nativas (`func_005B2930` primeiro) | 5–15%, aos poucos | contínuo |
| 14 | **G4**: sombras maiores | visual médio a alto | 2–4 dias |
| 15 | **Fase 4 e M6**: chamadas | baixo a médio | 1–2 dias |
| 16 | **G3**: MSAA | visual médio, caro na GPU | 2–3 dias |
| 17 | **G5**: efeitos em resolução cheia | depende do jogo | 1–3 dias |
| 18 | **Fase 5 e M7**: clang + ThinLTO, BOLT | 2–8%, difícil prever | 3–8 dias |
| 19 | **M10**: CPUs pequenas | só em CPUs fracas | horas |
| 20 | **G7**: pacotes de texturas | indireto (mods) | 1–2 dias |
| 21 | **G6**: widescreen Hor+ | visual alto | 5+ dias |
| 22 | **F3**: 120/144 fps para o jogador | depende do item 3 | variável |

A ordem prioriza duas coisas: as ferramentas de medição primeiro, e depois os itens baratos de ganho alto. As fases
gráficas podem correr em paralelo às de desempenho, porque mexem em arquivos diferentes (`vulkan_bridge.c` e
`rsx_engine_bridge.c`, não o lifter). Cada fase que muda o codegen exige retreinar o PGO antes da comparação final.

**A trilha do Windows corre à parte**, porque mexe só no empacotamento e no launcher (`packaging/`,
`scripts/release/`), e é ela que define a 0.6.1:

| # | Item | Resolve | Esforço |
|---|---|---|---|
| W-a | **W1.1 a W1.3**: medir, cortar e encurtar os caminhos | o limite de 260 caracteres, na causa | 1–2 dias |
| W-b | **W1, contra uso errado**: `.cmd` que detecta o zip | o jogo rodado sem extrair | horas |
| W-c | **Instalador Inno Setup** (`docs/ROADMAP.md`) | pasta curta e checagem antes de copiar | cerca de 1,5 dia |
| W-d | **W1.4**: junction automática | caminhos que continuarem longos | 1 dia |
| W-e | **W3**: matriz de teste no Windows 10 e 11 | "Windows 10 needs testing" | 1–2 dias |
| W-f | **W2.1 e W2.2**: assinatura e launcher `.exe` | SmartScreen | 1–3 dias, mais a espera pelo certificado |
| W-g | **W2.3**: teste do hospedeiro assinado com DLL | Smart App Control | 1–2 dias |
| W-h | **W4**: validação da 0.6.1 | a release | cerca de 1 dia |

**A trilha de atualizações** também mexe só em `packaging/` e `scripts/`, e **entra na 0.6.1** junto com a do
Windows (decidido em 19/11). O jogador não tem como deixar de compilar na instalação (Parte 10, "Por que o jogador
sempre compila uma vez"), mas com ela passa a compilar uma vez só, em vez de recompilar por inteiro a cada correção
pequena. A U-a e a U-b vêm primeiro: são as mais baratas e já evitam o rebuild por mudanças de documentação, como a do
`90a666c`.

| # | Item | Resolve | Esforço |
|---|---|---|---|
| U-a | **U1**: identidade só com o que afeta o binário | rebuild por docs, testes, launcher ou versão | horas |
| U-b | **U4**: política dos perfis de PGO | rebuild dos 84 chunks a cada versão | regra de release |
| U-c | **U2**: reaproveitar a tradução | a etapa de tradução em toda atualização | cerca de 1 dia |
| U-d | **U3**: ccache separado por CPU | a recompilação completa quando só os bridges mudam | 1–2 dias |
| U-e | **U5**: validar os três cenários | — | cerca de 1 dia |
| U-f | **U6**: `-O1` nos chunks PPU frios, guiado pelo PGO | o tempo da primeira compilação | 1–2 dias, mais medição; pode ficar para depois da 0.6.1 se a medição não mostrar ganho |

**A trilha de tamanho** também mexe só em `packaging/` e `scripts/release/`, menos a S3, que mexe na arquitetura:

| # | Item | Resolve | Esforço |
|---|---|---|---|
| S-a | **S1.1**: medir o tamanho por pacote e por diretório | define as prioridades | horas |
| S-b | **S1.2**: FFmpeg mínimo | provavelmente o maior corte | 1–2 dias |
| S-c | **S1.4**: launcher leve no Windows (junto com a W2) | GTK, ICU e dependências | 2–4 dias |
| S-d | **S1.3**: um compilador só | LLVM ou GCC duplicado | 1–2 dias, mais medição |
| S-e | **S1.5 a S1.7**: limpeza, compressão e validação | o resto | 1–2 dias |
| S-f | **S2**: download sob demanda | o download das atualizações | cerca de 1 semana |
| S-g | **S3**: engine pronta mais módulo do jogo | o toolchain completo no pacote | semanas, depois das fases 1 a 3 e da M3 |

**A trilha do launcher** mexe só no `packaging/launcher.py` e entra **na 0.6.1** (pedido em 19/11). Ela depende
da decisão sobre a S1.4: se o launcher do Windows deixar de usar GTK, a sidebar precisa ser feita nas duas
interfaces.

| # | Item | Resolve | Esforço |
|---|---|---|---|
| L-a | **L1**: páginas numa sidebar à esquerda | navegação entre Game, Settings, Keyboard, Controller e Log | cerca de 1 dia |

## Parte 15: as duas edições 100% nativas (N1 a N4)

Decidido em 22/11: tirar do caminho de execução, nas duas edições, tudo o que ainda interpreta o PS3 em tempo real,
antes dos perfis de PGO da Premium (E4). Parte do "Plano para 100% nativo" que o autor escreveu, ajustado ao que o
código e as medições mostram.

### Onde cada parte está hoje

| Parte | Hoje | N |
|---|---|---|
| PPU (lógica do jogo) | Traduzido para C++: 84 chunks na normal, 117 na Premium | — |
| Chamadas do sistema (HLE) | Reimplementadas no port e no SDK | — |
| Imagem SPU `615f0131…` | Traduzida, registrada pelo hash (igual nas duas edições) | — |
| Tarefa de áudio SPU `e33837bb…` | Traduzida abaixo do "data tail"; o resto interpretado (~1,2% das amostras) | N1 |
| Codec MP3 (`flashMP3.pic`) | Traduzido só com o SHA-256 conferido; outro firmware fica interpretado | N1 |
| Codec ATRAC (`flashATRAC.pic`) | Interpretado; nunca visto em uso | N1 |
| Shaders RSX | Traduzidos para SPIR-V na primeira vez que aparecem; cache por hash e `VkPipelineCache` em disco | N2 |
| GPU (comandos GCM/RSX) | O motor relê o command buffer do PS3 a cada frame (`gcm_bridge.c`, `rsx_engine_bridge.c`) | N3 |
| Memória e registradores | Layout do PS3: big-endian, 32 bits, contexto PPU | N4 |

**Gargalo hoje:** o `runTaskMain` (PPU traduzido) usa 84–93% de um núcleo em STG02 e é o que limita o fps; a thread
de render fica em ~45% e a de áudio em ~45%. As fases abaixo tiram camadas interpretadas, mas quase não mudam o fps; o
ganho de fps continua vindo do PPU (Fase 1 da Parte 5, registradores locais).

**Regras para as duas edições:** as imagens SPU e os arquivos de dados (shaders, `_fpk`) são os mesmos nas duas, então
N1 e N2 valem para as duas de uma vez. O que depende do EBOOT (endereços de funções do renderer em N3 e N4) entra no
perfil de cada edição no `recompile.json`, como na E1. Cada passo tem uma chave `PORT_*=0` que volta ao comportamento
antigo, e cada fase é testada nas duas edições.

### N1: SPU de áudio todo traduzido (2–4 semanas)

1. Medir o que sobra interpretado com `PORT_SPU_PROFILE` em STG02, stg08 e um capítulo com vídeo, nas duas edições.
2. `PORT_SPU_MISS_LOG=1`: registrar cada endereço de local store que cai no interpretador (uma vez por endereço), para
   regressões aparecerem nos testes.
3. Aceitar uma lista de SHA-256 conhecidos do `flashMP3.pic` (outras versões do firmware), em vez de um só.
4. Estender o `lift_audio_spu.py` às entradas restantes: saltos indiretos por tabela (tabelas resolvidas e passadas
   ao lifter) e overlays carregados em tempo de execução (cada um identificado pelo SHA-256 e pelo endereço de carga).
5. Traduzir o `flashATRAC.pic` do mesmo jeito que o MP3, se ele aparecer em alguma rota.

O gerador **não** passa a falhar quando sobra algo sem tradução (o `--allow-partial` fica): um jogador com uma imagem
inesperada continuaria jogando com o interpretador, em vez de ficar sem build.

**Pronto quando:** `PORT_SPU_MISS_LOG` não registra nada nas rotas de teste das duas edições; blocos de áudio atrasados
≤ 0,2% em combate; fps de STG02 igual ou melhor.

> **Passos 1–3 feitos em 22/11.** O `PORT_SPU_PROFILE` não chegou a gravar nada em 60 s de luta: ele grava a cada
> 2^26 passos interpretados, e o interpretador não chega a isso. `PORT_SPU_MISS_LOG=1` (`spu_interp_bridge.c`) mostra
> **as mesmas 18 entradas nas duas edições** em STG02: `0x030BC`, `0x06E2C`, `0x06EB0`, `0x075F8`, `0x078E0`,
> `0x07AAC`, `0x07AD8`, `0x07F54`, `0x08360`, `0x08AF0`, `0x0AFC4`, `0x0AFC8`, `0x0E7E0`, `0x0F400`, `0x10A54`,
> `0x125A0`, `0x1643C` e `0x16470`. Todas ficam dentro das 33 funções que o `lift_audio_spu.py` deixa interpretadas
> (`port_audio_interpret_only`): elas fazem uma chamada indireta dentro de outra chamada, e o resolvedor geral do
> runtime (`spu_indirect_branch`) encerra a tarefa quando o alvo não tem tradução. O MP3 passou a uma tabela de
> versões (`MP3_VERSIONS`); só a conferida está nela, e nenhuma outra é conhecida ainda. **Próximo (passo 4):** dar
> a essas chamadas um caminho próprio do port, que roda o alvo traduzido ou, sem tradução, interpreta só o alvo até
> o retorno, e então traduzir as 33 funções.
>
> **Passo 4 feito em 22/11 (tarefa de áudio).** O `lift_audio_spu.py` troca, no código traduzido da tarefa e dos
> overlays, o `spu_drain_call` do runtime (e o resolvedor indireto dentro das chamadas) por `port_audio_drain`
> (`spu_bridge.c`): ele roda o alvo traduzido e, onde não há tradução, interpreta só até o retorno, a próxima entrada
> traduzida ou a syscall da tarefa (`0xA70`, segunda parada do interpretador, `port_spu_interp_stop2`), em vez de
> desfazer a tarefa inteira. Só fica interpretada uma função com palavra que o tradutor não aceita. Resultado:
> **0 funções da tarefa interpretadas** (eram 33), 366 entradas do MP3 e 72 do módulo como antes. Em STG02, 60 s,
> GPU integrada: `PORT_SPU_MISS_LOG` vazio nas duas edições (a tradução antiga dá 18 entradas), 0 underruns em 938
> blocos, 54,8 fps na normal e 54,7 na Premium. O áudio gravado (`AUDIO_WAV`, 119 s) tem o mesmo nível da tradução
> antiga (RMS mediano 0,051 contra 0,050, mesmos 332 trechos de silêncio, sem NaN nem saturação).
> `PORT_AUDIO_INTERPRET=1` continua interpretando tudo. Testes: `tests/test_lift_audio.py`.
>
> **Rotas extras, automatizadas (23/11).** O `PORT_WINDOW_DUMP_TRIGGER` passou a gravar um quadro a cada vez que o
> arquivo reaparece, e com o `PAD_FILE` um script dirige os menus olhando a tela. Com um save avançado, jogado nas
> duas edições: Free Mission `CHL/010` (stg08, a fase do módulo de áudio; `mission/missionlist.rmld` dá a fase de
> cada missão), uma missão do capítulo 4 (stg19), a Prologue (stg02) e o vídeo de abertura inteiro (4.076 quadros,
> com áudio, `status=0/0`; é o único vídeo do disco, as cenas da história são do motor). **`PORT_SPU_MISS_LOG` vazio
> em todas.** Underruns só no instante em que uma fase carrega (8 de 938 blocos num intervalo de 5 s), nenhum na
> luta. Na Premium, o menu "Custom Soundtrack" abre e desenha (`ui/ptse`), com a playlist "PREMIUM TV SOUND" ativa,
> e o jogo carrega `soundlist_PTSE.rsdl` e `PREMIUM.lst` (a normal, `soundlist_NRM.rsdl`). As músicas originais
> entram em eventos da missão (`ORG_WIZ_1` na Prologue, `PLAYER_BGM`), que a rota automática não alcançou: falta
> ouvir uma delas jogando. O ATRAC não apareceu em nenhuma rota (passo 5 sem uso).

### N2: shaders prontos antes de o jogo rodar (3–5 semanas)

1. `PORT_SHADER_DUMP=<pasta>` grava cada programa de vértice e de fragmento novo (bytes, hash e estado que entra na
   chave), para medir a cobertura.
2. Achar onde o jogo guarda os programas (`UserShaderNew.fpk`, `shaderNew/*.vpo|fpo`) e extrair a lista completa
   **do disco do jogador, no build**: o repositório não pode trazer nem os shaders nem dumps deles.
3. `scripts/build/lift_shaders.py` traduz a lista com o mesmo tradutor do SDK e gera uma tabela `hash → SPIR-V`
   compilada no binário, fora do Git como o resto do código gerado.
4. O backend busca primeiro na tabela; o que faltar é traduzido como hoje e registrado (`PORT_SHADER_MISS_LOG=1`).
   Os pipelines Vulkan são criados no carregamento.

**Pronto quando:** nenhum shader traduzido em tempo real nas rotas de teste; imagem igual à atual; sem engasgos ao
entrar numa fase nova.

> **Medido e feito em 23/11 (cache de SPIR-V).** O custo não está nos pipelines: o `VkPipelineCache` em disco já
> deixa a criação em 2,8 ms para 168 pipelines. Está na tradução HLSL → SPIR-V: 336 traduções (60 programas
> distintos, ~3,5 ms cada, o motor traduzia os dois programas de cada pipeline novo) e 1,2 s no primeiro minuto de
> STG02. E uma tabela gerada no build a partir dos `.vpo`/`.fpo` do disco não cobriria o que roda: o HLSL de um
> programa muda com o estado do desenho (layout de vértices, cubo/volume/sombra, gama, formato do alvo, alpha test),
> e essas variantes só aparecem jogando. Por isso a tabela virou um **cache de SPIR-V por hash do HLSL**
> (`vk_spirv`, `vulkan_bridge.c`): um texto é traduzido uma vez na sessão e gravado em `spirv.bin`, ao lado do cache
> de pipelines, para as próximas. O arquivo vale para o mesmo tradutor (`PORT_SPIRV_ID`: commit do SDK, patches do
> port e compiladores, do CMake), não para o executável, então as duas edições o compartilham. Na segunda rodada de
> STG02: **0 traduções** (eram 60 programas, 1.183 ms); a Premium reaproveitou os 60 da normal. `PORT_SHADER_CACHE=0`
> desliga; `PORT_SHADER_MISS_LOG=1` registra cada tradução. `scripts/perf/drive_game.sh` (o roteiro de botões e
> capturas usado na N1) entrou no repositório. Falta: cobrir as outras fases e menus (cada lugar novo traduz uma
> vez, na primeira visita) e, se valer, aquecer o cache no build com uma rota automática.

### N3: renderer nativo no lugar do motor RSX (meses, por partes)

1. Mapear o renderer do jogo: as funções que montam comandos (`cellGcmSet*`, escrita direta no FIFO, troca de render
   target, flip), agrupadas em frame, passe, material e malha (`docs/RENDERER.md`), com os endereços de cada edição.
2. Substituir as funções do nível mais alto possível por chamadas a um renderer Vulkan próprio, com o mecanismo de
   símbolo fraco já usado na busca nativa e no limitador; `PORT_NATIVE_PASS=hud,scene,...` liga um passe de cada vez.
3. Ordem: HUD e menus 2D; vídeos; cena principal; sombras e profundidade; pós-processamento e partículas.
4. Quando todos os passes forem nativos, o motor RSX fica só atrás de `PORT_RSX_LEGACY=1`.

O código traduzido depende da semântica do RSX (semáforos, labels, reports, flip): cada passe precisa manter isso. É
a parte mais longa e de maior risco, e quase não muda o fps (a thread de render não é o limite).

> **Passo 1 começado em 23/11.** `scripts/analysis/gcm_map.py` lê o código traduzido e acha, em cada função, os
> cabeçalhos de comando que o jogo monta (`lis` com o `count`, `ori` com o método NV4097), e quem a chama. Nas duas
> edições: **32 das ~19 mil funções escrevem comandos**, e todos os desenhos do jogo passam por **3** delas
> (`func_00456548`, `DRAW_ARRAYS`, 9 chamadores; `func_00456B38` e `func_005B4718`, indexados). O resto é passe
> (alvos de render, limpeza, viewport) e material (shaders, blend, stencil, alpha, cull). As 32 são as mesmas na
> Premium, com os endereços deslocados. Mapa e endereços em `docs/RENDERER.md`. Falta no mapa: métodos calculados a
> partir de um índice (texturas, constantes) e os comandos da `libgcm`; depois, medir em jogo o que cada função de
> desenho desenha e ler os argumentos delas (malha, material, alvo).
>
> **Passo 1, medição em jogo (23/11).** Opção de build `PORT_DRAW_PROBE` (desligada por padrão): as funções de desenho
> de cada edição (`chunk_anchors` "draw") ganham um wrapper que conta as chamadas por quem chamou. Com
> `drive_game.sh`: os menus desenham só por `func_00456548`, 95% vindo do sistema 2D (`func_0044F468`); na luta, o
> 2D/HUD faz ~150 chamadas por quadro, a cena 3D ~36 (por `func_005B2488` → `func_005B4718`, cada uma em vários
> lotes) e há 4 passes de tela cheia por quadro (`func_0045ACE8`). Todo desenho passa por essas funções. Próximo: ler
> os argumentos do caminho 2D (o primeiro passe nativo, HUD e menus). Detalhes em `docs/RENDERER.md`.
>
> **Passo 2, o caminho 2D (23/11).** `func_0044F468` é o interpretador da **lista de comandos de render do motor**
> (53 operações por tabela de saltos; `r3` é o objeto de dispositivo). Com o wrapper contando a operação de cada
> registro: ~100 mil comandos/s nos menus e no HUD; cada desenho (op9, `DRAW_ARRAYS`) vem com op20, 21, 23 e 34, que
> gravam campos do dispositivo, e com várias op5 (estado de render). As operações só guardam estado; o desenho o lê e
> emite os comandos RSX. O passe nativo entra no desenho, em cima desse dispositivo. Tabela em `docs/RENDERER.md`.
> Próximo: decodificar os campos do dispositivo e as operações de textura e shader.
>
> **Dispositivo, primeira leitura (23/11).** `PORT_DRAW_DUMP` despeja o dispositivo e os objetos para que ele aponta
> nas primeiras chamadas de cada lugar que desenha. Decodificado: a tela (1280×720), o alvo de render atual, a
> declaração de vértices, o endereço dos vértices de cada desenho e o buffer de comandos RSX. Um sprite são 6 vértices
> de 24 bytes (posição float3, cor RGBA8, UV float2), num buffer circular da memória principal. Falta a ligação de
> textura e de shader.
>
> **Material decodificado (23/11).** As operações 30–41 usam um gerenciador de efeitos no estilo CgFX (handle =
> efeito << 16 | parâmetro; os efeitos têm nome). O 2D usa o efeito `SH_PRETRANS_TEX_COL_P`; a op34 liga a textura ao
> sampler global `S_Simple` e a op35 dá o estado do sampler. O objeto de textura traz um `CellGcmTexture` completo (na
> tela de logos: DXT5, 2048×1024). O caminho 2D está todo mapeado, menos os campos de estado de render da op5.
> Próximo: esses campos e o protótipo do passe nativo do 2D (`PORT_NATIVE_PASS=hud`).
>
> **Passe nativo do 2D, etapa 1 (captura) feita em 23/11.** Opção de build `PORT_NATIVE_PASS`
> (`native_pass.cpp`): um rastreador de estado nos comandos do motor monta, para cada desenho do 2D, o registro
> nativo completo (efeito, `CellGcmTexture`, sampler, vértices copiados). Não precisa rastrear o estado de render: a
> op5 o emite direto no buffer RSX. Validado nos menus e na luta: ~4 mil desenhos 2D por segundo, a maioria com
> `SH_PRETRANS_TEX_COL_P`, texturas só DXT1/3/5. Etapas seguintes: desenhar os registros numa imagem à parte e
> comparar com o quadro do motor RSX; depois, o marcador no buffer de comandos que troca o desenho na ordem certa.
>
> **Etapa 3 (substituição) feita em 23/11; a etapa 2 ficou desnecessária**, porque a comparação passou a ser direta
> (passe ligado e desligado, mesma tela). `PORT_NATIVE_PASS=hud`: o desenho do jogo dá lugar a um `NO_OPERATION`
> marcado no buffer de comandos, depois do flush de estado do próprio jogo, e o motor RSX desenha o registro nativo
> nesse ponto da sequência, com shader e vértices próprios e a textura pelo seu cache. Título, menus e HUD da luta
> saem iguais ao motor RSX; ~4 a 9 mil desenhos nativos por segundo. Detalhes em `docs/RENDERER.md`.
>
> **Mais efeitos e os passes de tela cheia, 23/11.** O passe cobre agora os quatro efeitos do 2D
> (`SH_PRETRANS_TEX_COL_P`, `SH_PRETRANS_COL_P`, `SH_PRETRANS_TEX_COL_MUL_P`, `SH_PRETRANS_TEX_P`), cada um com o
> programa de fragmento do próprio jogo escrito à mão, e a declaração de 20 bytes dos passes de tela cheia (o vídeo
> de abertura, as composições). A textura e o sampler passam a vir da unidade 0, que o flush do jogo já ligou, pelo
> bind do próprio motor (alvos de render, qualquer formato). Edição normal e Premium: logos, vídeo, título, menus,
> configuração da missão, cena e luta iguais ao motor RSX; na luta ~95% dos desenhos do caminho 2D são nativos
> (~7.500/s); com o jogo ficam os filtros (`SH_BLOOMFAKE_*`, DOF, FXAA, gauss, radial blur), `SH_MATERIAL_SHADOW_P` e
> o quadro de cor de tela cheia (fica branco e opaco por cima dos logos, a entender). Custo: 49,7 fps contra 48,9
> com o passe desligado.
>
> **Filtros de tela cheia, 23/11.** O motor passou a escolher o shader pelo programa de fragmento que o flush do jogo
> ligou (hash estrutural), não pelo nome do efeito, que fica velho nos passes de tela cheia (era isso o "quadro
> branco": uma cópia de textura). Shaders escritos à mão para 13 programas: sprites, cópia, bloom, profundidade de
> campo, gauss 5×5, radial blur e FXAA; qualquer outro é desenhado do mesmo registro com a tradução do programa do
> jogo. Nas duas edições, a rota inteira sai igual ao motor RSX com **nenhum desenho do caminho 2D com o jogo**. Custo
> neutro (52,7 contra 53,1 fps, dentro da variação). Detalhes em `docs/RENDERER.md`.
>
> **Cena 3D, etapa 1, 28/11.** Os lotes do desenho indexado viram registros (streams de vértice, buffer de índices de
> 16 bits): `PORT_NATIVE_3D=check` confere a decodificação com o que o desenho do jogo pôs (100% dos ~600 mil lotes da
> rota, nas duas edições) e `PORT_NATIVE_3D=draw` troca o desenho do jogo por um marcador, com o motor desenhando a
> partir do registro. Imagem igual; custo medido de novo depois, empatado (opcional por enquanto). Próximo: desenhar os lotes direto
> no backend e escrever os programas de material mais usados.
>
> **Cena 3D, etapa 2, 28/11.** Os 37 programas de fragmento da cena da edição normal (materiais com G-buffer, sombra, rampa de luz,
> neblina) ganharam shader nativo. Foram transcritos da tradução por `scripts/shaders/fp2native.py` e conferidos contra
> ela por `fpcheck.py`, que interpreta os dois com entradas, constantes e texturas aleatórias: todos iguais.
> `eng_pipeline_get` usa o shader de fragmento nativo sempre que o programa está na tabela (`PORT_NATIVE_SHADERS`), e
> o descompilador de programas de fragmento não roda. Mais dois que só a Premium desenha. Rota logos → luta:
> todos os desenhos nativos na edição normal, todos menos 1 na Premium. Imagem igual. Próximo: vertex programs pelo mesmo caminho, desenhar os lotes direto no backend e
> cobrir outras fases.
>
> **Cena 3D, etapa 3, 28/11.** Os 22 vertex programs da rota (skinning por textura de vértice, luz, neblina) também
> ganharam shader nativo, pelo mesmo caminho. As tabelas transcritas são programas do jogo, então saíram do
> repositório. Agora são geradas localmente em `src/native/` por `scripts/shaders/make_tables.py`, a partir dos dumps de
> shader do próprio jogo, e o motor só as inclui se existirem. Rota logos → luta: todos os desenhos com vertex e pixel
> shader nativos nas duas edições, imagem igual.
>
> **Custo das etapas 3D, medido de novo, 28/11.** As primeiras medições não valiam: as variáveis foram passadas ao
> benchmark num argumento só, e o script também não achava a luta com o passe ligado nem fechava o tutorial (corrigido:
> marcadores contam no `[fstat]`, tutorial reconhecido por captura de tela). Quatro medições por configuração: só 2D
> 51,9 fps, com 3D pelo registro 51,7, com shaders nativos 51,6. Empate dentro da variação (±3,5).

> **Tabelas das 12 missões, 30/11.** Dumps das 12 missões nas duas edições: 49 programas de fragmento e 16 vertex
> programs fora das tabelas. O transcritor aprendeu a grafia das cenas com mapa cúbico, e as tabelas locais passaram a
> 83 e 37 programas (43 dos 49 e 15 dos 16). Faltam 6 que leem o cubo e 1 vertex program com registrador de condição.
> No jogo, 12 missões por edição: 0,73% dos desenhos com pixel pela tradução na normal e 0,76% na Premium, quase todos
> do cubo; missões 5, 9 e 11 sem nenhum. Detalhes em `docs/RENDERER.md`.
>
> **Busca em mapa cúbico, 01/12.** Os shaders nativos leem o cubo; os 6 programas entraram nas tabelas (89 e 37).
> No jogo, nas 5 missões que usam o cubo: 41 desenhos pela tradução na normal (outro programa, missão 3) e 0 na Premium.
> Os dois programas que faltavam (`459b7959ae789c49` e o vertex program da missão 10) também entraram: 90 e 38, todos
> os dos dumps. Nas missões 3 e 10, com 200 s de luta: 0 pela tradução, menos 101 desenhos de um programa novo
> (`dcca0b5015fdf024`, missão 10 normal), ainda sem coleta.
> Fps com as tabelas 90 e 38 contra a tradução (STG02, normal): empate, 52,6 contra 52,7 no pior trecho de 5 s.
> Decisão (01/12): manter os shaders nativos, desligados por padrão.
> Com a contagem por programa, os dois últimos (`459b…` e `528d…`) foram vistos em uso nativo nas duas edições.
> Novos na missão 10 normal: `dcca0b5015fdf024`, `586e8a695d415d87` e o vértice `5fbb7804405da3e3`, coletados pelas
> partidas nativas e instalados (tabelas 92 e 39). O `dcca…` foi visto em uso nativo (Premium); o
> `586e…` e o `5fbb…` ainda não apareceram com as tabelas novas.
> Menus, galeria, loja e preparação visitados nas duas edições sem nada na tradução; na missão da Rider Road, um
> programa novo (`71a5e7b42d26b5bd`), coletado e posto nas tabelas (93 e 39); visto em uso nativo
> nas duas edições.
> 12 missões por edição com 200 s de luta: 5 programas novos (missões 6, 9 e 12), coletados, transcritos e postos nas
> tabelas (97 e 40) em 02/12; nada mais pela tradução.

### N4 (pontual): sair do modelo de máquina do PS3

Não como meta. Só as funções mais quentes que o perfil apontar, reescritas à mão com estruturas do host e conversão
de endianness só na fronteira, como já foi feito na busca nativa (`ppu_native.cpp`). O resto continua traduzido.

### Ordem

| # | Item | Esforço |
|---|---|---|
| N-a | N1, passos 1–3 (medir, `PORT_SPU_MISS_LOG`, hashes do MP3) | dias |
| N-b | N1, passos 4–5 (entradas restantes, ATRAC) | 1–3 semanas |
| N-c | N2 | 3–5 semanas |
| N-d | N3, mapa do renderer e HUD | 1–2 meses |
| N-e | N3, cena, sombras, pós-processamento | meses |

