# Vulkan Dual GPU no Linux · contexto para outra IA

Documento independente para Claude ou qualquer assistente técnico. O repositório `vulkan-dual-gpu-poc` usa C++20 e CMake. A branch `feature/vulkan-dmabuf-dual-gpu` parte de `21203e6`. O commit `1ba79ca` contém a implementação e o `988edcf` contém os scripts de teste.

## Pergunta e resultado

Queremos transportar frames originais de uma GeForce RTX 3090 para outra sem o `memcpy` de pixels pela CPU. A GPU B renderiza. A GPU A recebe, faz a cópia para a imagem local e apresenta via Wayland. Apenas a liberação do slot volta a habilitar a escrita em B. Nenhum frame volta à GPU B. Geração de frames e LSFG ficam fora desta etapa. CUDA entrou no escopo por decisão do usuário, apenas como transporte.

**A PoC transfere de VRAM para VRAM pela NVLink com o backend `cuda-nvlink`, confirmado pelos contadores.** Em 4K RGBA8 a travessia leva 0,63 ms e a soma das cópias GPU 2,12 ms. **Os backends DMA-BUF, só com Vulkan, passam por RAM e PCIe, sem tráfego NVLink mensurável.** A bridge está ativa, a topologia mostra NV4 e o diagnóstico P2P mostra leitura e escrita OK. Em outro teste, o usuário mediu CUDA P2P em 26,4 GB/s unidirecional, 50,8 GB/s bidirecional e cerca de 1,15 µs de latência. Estes são dados históricos de outro caminho de acesso. O teste isolado desta PoC mediu 52 GB/s em um sentido.

## Host observado

- Arch Linux, kernel 7.4.0-3-cachyos, GNOME Shell e Mutter 51.2, sessão Wayland.
- Threadripper 7970X, Pro WS TRX50-SAGE WIFI. Duas RTX 3090 GA102, 24 GiB cada.
- Driver proprietário 621.73.07, loader e headers Vulkan 1.4.370, dispositivos 1.4.371, validação 1.4.370, GLFW 3.5.1, GBM do Mesa 26.3.3.
- GPU 0 em `0000:41:00.0`, nó `/dev/dri/renderD129`. GPU 1 em `0000:83:00.0`, nó `/dev/dri/renderD128`. Confirmar com `--probe` a cada mudança de configuração. Ambas têm o mesmo nome e driverUUID, e deviceUUID distintos.
- O Vulkan enumera dois grupos de um dispositivo. Não há um grupo comum para consultar recursos de peer memory entre estas placas via `vkGetDeviceGroupPeerMemoryFeatures`.
- Manter o sistema intacto. Não alterar driver, kernel, DKMS, clocks, perfis de energia ou configurações do compositor.

## Por que a primeira estratégia falhou

O commit `268838d` exportava uma imagem de tiling ótimo com `OPAQUE_FD`. Consultava `vkGetMemoryFdPropertiesKHR` para esse tipo, o que viola o VUID 00674. O commit `1dab690` mudou para buffer, ainda opaco, e reaproveitava o índice e tamanho exportados. O handle opaco exige correspondência de deviceUUID e driverUUID. O índice numérico não prova compatibilidade. O semáforo timeline opaco também era importado temporariamente, operação vedada para timeline. Não há log que recupere o VkResult exato das execuções antigas.

Em `21203e6`, o loop efetivo copiava de uma imagem em B para um buffer coerente mapeado, depois via `memcpy` para outro buffer em A e deste para a imagem local. O tempo antigo rotulado como renderização incluía a primeira cópia GPU. O frame no código tinha 1920×1080, a janela 1280×720. Não atribuir automaticamente os 16,5–17,3 ms históricos de CPU a 4K.

## Descoberta determinante

A lista de formatos e modifiers comuns é necessária, mas só o FD exportado revela se o destino o aceita. Para os quatro formatos, apareceram seis modifiers NVIDIA e o linear. Os nativos exigem alocação dedicada. Nos testes com alocações locais de B, a GPU A retornou `VK_SUCCESS` e máscara de tipos do FD igual a zero. Isso interrompe a tentativa antes de alocar em A. O teste `--device-local-only` impede o uso de RAM como alternativa.

O caso que passou em 4K RGBA8 usa `0x0300000000606015`, DRM nativo, um plano, pitch 15360, alocação 35389440 bytes. B exporta de um tipo sem flags de propriedade, no heap não local. A recebe `fdBits=0x11` e requisitos de imagem `0x3`, logo a interseção é `0x1`. O tipo 0 decorre desse bit válido. **Máscara 0 é rejeição. Índice 0 pode ser válido.** A aplicação não mapeia essa memória no caminho DMA-BUF. O formato de layout NVIDIA não determina a localização física.

## Como a NVLink funcionou

A GPU A não precisa importar a VRAM de B. Cada placa exporta a própria memória local por `OPAQUE_FD` ao CUDA da mesma placa, e o CUDA copia entre elas. **Uma cópia entre dois buffers exportados pelo Vulkan retorna sucesso, mas vai por PCIe a 8 GB/s. Com memória CUDA nativa em um dos lados, vai pela NVLink a 52 GB/s.** Por isso há um buffer CUDA intermediário em A. Não remover esse buffer sem conferir os contadores. O backend verifica a rota na inicialização e no fim. Os detalhes estão em [docs/TRANSPORTE.md](docs/TRANSPORTE.md#nvlink-com-cuda).

## Ida e volta para geração de frames

`--round-trip N` envia um frame à outra placa e devolve N frames substitutos, sem LSFG. As imagens Vulkan são acessadas pelo CUDA como arrays, sem cópia entre imagem e buffer. **A regra da rota vale também para imagens: um dos lados precisa ser memória CUDA nativa.** Em 4K RGBA8 com N = 2 o acréscimo foi de 2,7 ms por frame real, com P99 de 3,1 ms. Em `rgba16f` foi de 5,0 ms. O modo não mede LSFG, jogo real ou apresentação. Consulte [os resultados e limites](docs/TRANSPORTE.md#ida-e-volta).

O próximo passo cogitado é um fork próprio do lsfg-vk, com licença GPL, que use este transporte. O gerador receberia imagens da própria placa. Não copiar código GPL para esta PoC.

## Medições que outra IA pode usar

Resultados locais de 24/12/2026, sem WSI, 3.000 frames RGBA8 em 3840×2160 por linha. Direção em índices Vulkan. Cópia GPU é a soma das durações locais de gravar o recurso compartilhado em B e copiá-lo para a imagem de A. Fim a fim vai da preparação do frame até a observação da fence de A, com três slots em voo.

| B → A | Backend | Cópia média | P95 | P99 | Fim a fim médio | FPS | PCIe Tx B / Rx A |
|---|---|---:|---:|---:|---:|---:|---:|
| 1 → 0 | dmabuf-native | 3,849 ms | 3,864 | 3,869 | 7,651 ms | 390,8 | 106,39 / 115,73 GB |
| 0 → 1 | dmabuf-native | 4,056 ms | 4,107 | 4,759 | 8,697 ms | 344,3 | 109,45 / 116,94 GB |
| 1 → 0 | dmabuf-buffer | 3,856 ms | 4,619 | 6,758 | 7,848 ms | 381,4 | 106,54 / 106,80 GB |
| 0 → 1 | dmabuf-buffer | 3,757 ms | 3,946 | 4,696 | 7,568 ms | 395,7 | 107,67 / 106,69 GB |

Com `cuda-nvlink`, em outra sessão do mesmo dia: 2,128 ms, 3,487 ms fim a fim e 858 FPS em 1 → 0, e 2,124 ms, 3,528 ms e 848 FPS em 0 → 1. NVLink Tx e Rx iguais aos 99,53 GB de frames. A GPU `83:00.0` está em PCIe x8 e a `41:00.0` em x16.

Nos quatro casos da tabela o NVML indicou **0 KiB de incremento de dados NVLink**. Os quatro links por placa também ficaram em zero em `nvidia-smi nvlink -gt d`. São 99,53 GB de pixels úteis em cada execução. As leituras PCIe são globais por GPU, com tráfego de protocolo e de outros processos. Sem Nsight Systems disponível. A ausência de incremento é evidência neste teste, sem estabelecer impossibilidade física de usar NVLink em outros arranjos.

Houve variação entre execuções. Na matriz curta de 120 frames por caso, a cópia nativa a 4K chegou a 16,53 ms em 1 → 0 e 9,16 ms em 0 → 1. O buffer ficou em 3,70 e 3,73 ms respectivamente. Na matriz curta, um backend medido logo após `host-visible` pode sair mais lento. Preferir séries longas ou um backend por execução. Não omitir estes resultados nem atribuir a variação a uma causa não medida. Na mesma matriz, o `memcpy` isolado do baseline em 1 → 0 foi 15,86 ms a 1080p e 68,04 ms a 4K. A janela FIFO recebeu imagens de teste em 4K reduzidas a 1280×720. Foram 138,9 FPS em 240 frames no backend nativo 1 → 0. A medição não observa o instante do scanout.

Os 48 testes de integridade incluem os cinco backends nos quatro formatos em ambas as direções com extensão 653×371, além dos controles de sincronização por CPU, auto em 4K, Wayland e mesma placa. A matriz headless e a matriz de validação Wayland têm 30 casos cada. Os arquivos originais locais estão em `reports/`. A análise completa está em [docs/TRANSPORTE.md](docs/TRANSPORTE.md).

## Onde continuar no código

- `src/gpu_select.cpp`, `capabilities.cpp` e `device_group.cpp` descobrem dispositivos, versões, features promovidas, modifiers, capacidades de memória e de semáforos.
- `src/memory.cpp` gerencia handles e FDs via RAII, tipos, tamanhos, pitch e planos. O exportador usa a lista de um modifier, o importador usa o layout explícito lido com os aspectos MEMORY_PLANE. FDs passam para o driver apenas após importação bem-sucedida.
- `src/transport.cpp` contém `IFrameTransport`, imagens DMA-BUF nativas e lineares, buffer DMA-BUF, GBM importado pelos dois lados e o baseline `host-visible`. Os recursos são persistentes por três slots.
- `src/cuda_transport.cpp` contém o backend `cuda-nvlink`, opcional por `POC_ENABLE_CUDA`, com um semáforo timeline por placa e posse `EXTERNAL`. `drain()` evita que uma falha do CUDA deixe A esperando para sempre.
- `src/round_trip.cpp` contém o modo `--round-trip`. `src/cuda_util.h` reúne os auxiliares CUDA usados por ele e pelo backend.
- `src/synchronization.cpp` e `app.cpp` usam submissões synchronization2, `FOREIGN_EXT` entre placas, GENERAL na fronteira das imagens e SYNC_FD binário temporário por sinal. O FD de sincronização tem semântica de cópia. A memória circula apenas no setup. A conclusão das duas fences libera o slot. O modo `--sync cpu` facilita o diagnóstico.
- `src/device_b_render.cpp`, `shaders/pattern.frag` e `src/device_a_present.cpp` geram o teste e apresentam em FIFO. `--checksum` compara B e A byte a byte, calcula FNV-1a e confere bits do frame ID. O checksum termina antes do compositor.
- `src/benchmark.cpp` e `telemetry.cpp` usam timestamps locais, relógio monotônico, orçamento de memória Vulkan e campos NVML. Os contadores são globais por GPU e podem incluir outros processos.

## Reprodução mínima

```bash
cmake -S . -B out/release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build out/release -j
ctest --test-dir out/release --output-on-failure
./scripts/diagnose.sh
WSI=1 ./scripts/validate.sh
FRAMES=120 FORMAT=rgba8 ./scripts/benchmark.sh
bin=./out/release/dual-gpu-poc
"$bin" --backend dmabuf-native --device-local-only --validation --headless --frames 8
"$bin" --render-gpu 0000:83:00.0 --present-gpu 0000:41:00.0 --backend dmabuf-native --format rgba8 --width 3840 --height 2160 --frames 3000 --benchmark --output reports/native
```

O teste de `dmabuf-native` restrito a memória local deve retornar falha explícita neste driver. Com `--backend auto` ele passa, via `cuda-nvlink`. Para apresentação, usar `--present`. O benchmark padrão roda sem WSI. Repetir invertendo PCI e com `dmabuf-buffer` e `cuda-nvlink`. Relatórios em JSON e CSV contêm as métricas por execução, com os erros dos caminhos rejeitados.

## Pergunta aberta para a próxima investigação

Com CUDA, a questão está resolvida. Falta saber se existe uma forma documentada de usar a ponte **só com Vulkan** neste driver. Outra frente é levar ao `cuda-nvlink` o acesso direto às imagens já usado em `--round-trip`, para eliminar as cópias entre imagem e buffer, cerca de 0,7 ms em cada placa em 4K. Verificar primeiro grupos, máscara do FD real e contadores de dados NVLink Tx/Rx, além dos bytes PCIe. Não forçar um índice quando a interseção é vazia. Não deduzir P2P do nome do backend, da presença da ponte ou da taxa de frames. Separar qualquer hipótese sobre APIs externas do resultado demonstrado nesta PoC.

Consultar a [discussão 550](https://github.com/PancakeTAS/lsfg-vk/discussions/550), o [fork dual GPU](https://github.com/charlesarcher/lsfg-vk/tree/feat/dual-gpu), o [projeto oficial](https://lsfg-vk.dev/), a [compatibilidade de handles Vulkan](https://docs.vulkan.org/spec/latest/chapters/capabilities.html) e o [NVML](https://docs.nvidia.com/deploy/nvml-api/latest/api/group__nvmlFieldValueEnums.html). A implementação é própria. Preservar as licenças dos projetos consultados.
