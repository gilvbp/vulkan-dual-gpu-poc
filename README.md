# Vulkan Dual GPU no Linux

A GPU B renderiza um padrão animado. A GPU A importa o frame, copia para uma imagem local e pode apresentá-lo no Wayland. A aplicação cria dois `VkDevice` independentes e mantém três slots em voo. O backend `cuda-nvlink` copia de VRAM para VRAM pela ponte NVLink. Os quatro caminhos DMA-BUF passam pela RAM e dispensam a cópia de pixels pela CPU. `host-visible` mantém a referência anterior com dois buffers mapeados e `memcpy`.

**Resultado nas duas RTX 3090** — Em 4K RGBA8 e 3.000 frames sem WSI, `cuda-nvlink` somou 2,12 ms de cópias GPU, com 0,63 ms na travessia entre placas, e atingiu cerca de 850 FPS nas duas direções. Os contadores NVLink registraram exatamente o volume dos frames. Sem CUDA, o transporte nativo em 4K RGBA8 de 1 para 0 mediu 3,85 ms de cópias GPU em média numa série de 3.000 frames sem WSI. A alocação compartilhada ficou no heap de sistema. Os contadores indicaram tráfego PCIe e nenhum incremento de dados NVLink. Houve variação em séries curtas. Consulte o [relatório técnico](docs/TRANSPORTE.md), a [tabela de medições](docs/medicoes.csv) e o [contexto portátil para outra IA](CLAUDE.md).

## Compilar no CachyOS ou Arch

Use um compilador C++20 com `std::format` (por exemplo GCC 13 ou superior), CMake 3.20+, Vulkan 1.3+ com synchronization2 e dynamic rendering, GLFW 3.4+ com Wayland, glslc e os headers de libdrm. O alvo de teste usa Vulkan 1.4. A consulta abaixo verifica pacotes sem instalar ou atualizar componentes.

```bash
pacman -Q gcc cmake ninja pkgconf vulkan-headers vulkan-icd-loader vulkan-tools \
  vulkan-validation-layers glfw shaderc libdrm mesa
pkg-config --modversion vulkan glfw3 gbm libdrm
cmake -S . -B out/release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build out/release -j
ctest --test-dir out/release --output-on-failure
bin=./out/release/dual-gpu-poc
"$bin" --help
```

O CMake compila e incorpora os shaders. Usa GBM 21.3+ quando disponível e detecta `nvml.h` e `libnvidia-ml` separadamente. Para indicar outro local do header, use `-DNVML_INCLUDE_DIR=/caminho/dos/headers`. Os recursos opcionais aceitam `-DPOC_ENABLE_GBM=OFF` e `-DPOC_ENABLE_NVML=OFF`. O backend `cuda-nvlink` é compilado quando `cuda.h` e a `libcuda` do driver estão presentes. Não usa nvcc nem o runtime CUDA. Desative com `-DPOC_ENABLE_CUDA=OFF` ou indique o header com `-DCUDA_INCLUDE_DIR=/caminho`. O programa não depende de LSFG ou geração de frames.

## Identificar as placas e executar

```bash
"$bin" --probe
./scripts/diagnose.sh --width 3840 --height 2160

# Janela Wayland em A, com o frame ID no canto superior esquerdo.
"$bin" --render-gpu 1 --present-gpu 0 --backend auto --frames 600 --present

# Identificadores PCI do host testado. Troque-os se a enumeração local for diferente.
"$bin" --render-gpu 0000:83:00.0 --present-gpu 0000:41:00.0 \
  --backend dmabuf-native --format rgba8 --width 3840 --height 2160 \
  --frames 3000 --benchmark --output reports/native-4k

# Diagnóstico isolado de VRAM. Aqui o driver devolveu uma máscara vazia.
"$bin" --backend dmabuf-native --device-local-only --headless --validation --frames 8
```

O seletor aceita índice Vulkan, PCI completo e deviceUUID. Dois índices iguais exigem `--allow-same-gpu`, um controle com dois dispositivos lógicos na mesma placa. `--probe` e `--headless` dispensam o compositor. A apresentação usa GLFW com Wayland explícito, swapchain FIFO e janela de até 1280×720. A resolução do frame transportado é definida por `--width` e `--height`. Um blit adapta o frame à superfície.

| Backend | Recurso compartilhado |
|---|---|
| `cuda-nvlink` | Um buffer `OPAQUE_FD` em VRAM por placa e cópia CUDA entre elas pela NVLink |
| `dmabuf-native` | Imagem com modifier não linear comum, priorizando NVIDIA |
| `dmabuf-linear` | Imagem DRM com modifier linear explícito |
| `dmabuf-buffer` | Buffer compartilhado, cópias imagem → buffer → imagem |
| `gbm-dmabuf` | BO do GBM com modifier acordado, importado nas duas placas |
| `host-visible` | Dois buffers coerentes separados e cópia via CPU |
| `auto` | Primeiro caminho funcional na ordem acima, com registro das tentativas |

Um backend explícito retorna erro se não funcionar. Dentro dos backends que exportam pelo Vulkan, a seleção tenta memória local e, quando necessário, tipos não locais válidos. `--device-local-only` restringe a exportação a memória local e exclui GBM e o baseline. O `cuda-nvlink` faz uma cópia de teste na inicialização e é recusado se os contadores não mostrarem tráfego NVLink. Nesse caso, `auto` segue para DMA-BUF. Veja `detail` no JSON para conferir os tipos e heaps escolhidos. Os formatos são `bgra8` (padrão), `rgba8`, `rgb10a2` e `rgba16f`.

## Validar dados e sincronização

```bash
VK_LAYER_VALIDATE_SYNC=1 "$bin" --headless --backend dmabuf-native \
  --validation --checksum --width 653 --height 371 --frames 32
"$bin" --headless --backend dmabuf-buffer --sync cpu --checksum --frames 12
WSI=1 ./scripts/validate.sh
```

O padrão contém dígitos, uma faixa de bits com o ID, gradientes, linhas móveis e um xadrez de um pixel. `--checksum` lê as imagens de B e A, compara todos os bytes e valida o ID. Rode em separado do benchmark. A inspeção de tearing na saída física requer observar o monitor. Para diagnosticar semáforos, `--sync cpu` espera a fence de B mesmo em DMA-BUF. `--sync sync-fd` exige semáforos binários externos. O padrão `--sync auto` usa semáforos timeline em `cuda-nvlink`, SYNC_FD nos backends DMA-BUF e fences no baseline. Em uma compilação sem CUDA, rode `CUDA_BACKEND= ./scripts/validate.sh`.

## Simular geração de frames na segunda GPU

`--round-trip N` envia um frame pela NVLink, produz N frames na outra placa e os devolve à placa do jogo. Os frames devolvidos são cópias marcadas, **sem interpolação e sem LSFG**. O modo mede só o custo do transporte, exige CUDA e aceita `rgba8` e `rgba16f`.

```bash
# --render-gpu renderiza e recebe de volta. --process-gpu faz o papel do gerador.
"$bin" --round-trip 2 --render-gpu 0 --process-gpu 1 --format rgba8 \
  --width 3840 --height 2160 --frames 2000 --benchmark --output reports/round-trip
"$bin" --round-trip 2 --format rgba8 --validation --checksum --frames 32
```

Em 4K RGBA8 com N = 2, equivalente a um multiplicador 3×, o acréscimo medido foi de 2,7 ms por frame real. Veja os [detalhes e limites](docs/TRANSPORTE.md#ida-e-volta).

## Medir e conferir relatórios

```bash
"$bin" --benchmark-all --format rgba8 --frames 120 --output reports/matrix
./scripts/check_reports.py --matrix reports/matrix.json
FRAMES=120 FORMAT=rgba8 WSI=1 ./scripts/benchmark.sh
./scripts/check_reports.py --matrix reports/rgba8-{headless,present}.json
```

`--benchmark` e `--benchmark-all` usam o modo sem apresentação por padrão. Adicione `--present` para incluir o compositor. A matriz usa ambas as direções do par selecionado e 1920×1080, 2560×1440 e 3840×2160. Para restringir a matriz, passe um backend específico. Cada prefixo gera JSON e CSV. Use prefixos distintos para preservar execuções anteriores.

A matriz guarda falhas de backend no campo `error` e exige ao menos um sucesso por direção e resolução. A validação com erros também produz saída não zero. `check_reports.py` usa Python 3 e compara os dois arquivos, percentis, cobertura e largura de banda. Os scripts aceitam `BIN` e `REPORT_DIR`. `reports/` e `out/` ficam fora do Git. Consulte [o método de medição e suas limitações](docs/TRANSPORTE.md#como-ler-as-metricas).
