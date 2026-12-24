# Transporte de frames entre duas RTX 3090

**Experimento de 24 de dezembro de 2026.** As duas placas conseguiram compartilhar frames por DMA-BUF sem `memcpy` da CPU. No melhor resultado médio de cada direção entre os ensaios de 3.000 frames 4K, as cópias GPU somaram 3,85 ms de 1 para 0 e 3,76 ms de 0 para 1. A evidência aponta para RAM e PCIe nesses caminhos. O backend `cuda-nvlink`, acrescentado depois, usa a ponte e está descrito em [NVLink com CUDA](#nvlink-com-cuda). A importação de uma alocação em VRAM da outra placa falhou, inclusive com NV4 ativo.

A [tabela CSV](medicoes.csv) reúne 35 execuções sem validação. Contém médias, valores agregados e percentis das cópias GPU. Os relatórios completos locais em `reports/` têm os demais percentis e os detalhes de cada alocação. O [README](../README.md) mostra como reproduzir os testes.

## Identificação do ambiente

O script `scripts/diagnose.sh` registrou Arch Linux, kernel 7.4.0-3-cachyos, sessão GNOME Wayland, GNOME Shell e Mutter 51.2, Wayland 1.26.0, GLFW 3.5.1, GBM do Mesa 26.3.3 e libdrm 2.4.134. A máquina tem Threadripper 7970X e placa Pro WS TRX50-SAGE WIFI. Compilação Release com GCC 16.2.1 e CMake 4.5.2. O loader e os headers são Vulkan 1.4.370, as placas informaram 1.4.371 e o driver proprietário informou 621.73.07.

| Índice Vulkan | PCI | Nó de renderização | VRAM | Grupo |
|---|---|---|---:|---:|
| 0 | `0000:41:00.0` | `/dev/dri/renderD129` | 24 GiB | 0 |
| 1 | `0000:83:00.0` | `/dev/dri/renderD128` | 24 GiB | 1 |

O código consulta deviceUUID, driverUUID, PCI e major/minor DRM. Os dois nomes e os driverUUID coincidem. Os deviceUUID diferem. Um grupo por placa impede que um único dispositivo lógico use [peer memory do grupo](https://docs.vulkan.org/spec/latest/chapters/memory.html) entre essas GPUs. A PoC usa dois dispositivos lógicos independentes.

## O que falhou antes da mudança

A análise do Git precedeu a implementação. O README antigo descrevia um estado intermediário. O loop de `21203e6` já usava dois buffers host-visible.

| Revisão | Caminho encontrado | Diagnóstico |
|---|---|---|
| `268838d` | Imagem ótima exportada com `VkExportMemoryAllocateInfo`, `vkGetMemoryFdKHR` e handle `OPAQUE_FD`. Importação por `VkImportMemoryFdInfoKHR` | Além da incompatibilidade dos deviceUUID, a consulta `vkGetMemoryFdPropertiesKHR` para handle opaco viola [VUID 00674](https://docs.vulkan.org/refpages/latest/refpages/source/vkGetMemoryFdPropertiesKHR.html). |
| `1dab690` | Buffer opaco. O importador conferia o bit do índice de B em A e reutilizava índice e tamanho. | O handle continua exigindo a mesma identidade física e de driver. A regra de reaproveitar parâmetros para FD opaco não torna duas placas compatíveis. A importação temporária do semáforo timeline também viola [VUID 03323](https://docs.vulkan.org/refpages/latest/refpages/source/VkImportSemaphoreFdInfoKHR.html). |
| `21203e6` | Imagem B → buffer de leitura coerente → `memcpy` → buffer de upload de A → imagem A → swapchain | Baseline preservado em `HostVisibleTransport`. A versão anterior esperava a fila inteira e usava duas posições. Agora o baseline usa o mesmo ring e renderizador dos demais testes. |

As [tabelas de compatibilidade Vulkan](https://docs.vulkan.org/spec/latest/chapters/capabilities.html) exigem deviceUUID e driverUUID iguais para memória e semáforos opacos. Não há registros suficientes para atribuir um VkResult específico às falhas históricas. O valor histórico de cerca de 0,61 ms abrangia o clear **e** a cópia para o buffer. O código transportava 1920×1080 e apresentava em 1280×720. Os 16,5–17,3 ms informados para CPU não constituem medição de 4K.

## Referências e decisões

A [discussão 550](https://github.com/PancakeTAS/lsfg-vk/discussions/550) descreve dificuldades de importação na NVIDIA, custo da ida e volta e a proposta de apresentar pelo dispositivo que processa. O [guia do fork](https://github.com/charlesarcher/lsfg-vk/blob/feat/dual-gpu/docs/Dual-GPU-Guide.md) descreve o retorno dos frames ao dispositivo da aplicação. Na revisão consultada, [a camada](https://github.com/charlesarcher/lsfg-vk/blob/feat/dual-gpu/lsfg-vk-layer/src/swapchain.cpp) restringe a troca entre placas ao layout linear, enquanto [a abstração de imagem](https://github.com/charlesarcher/lsfg-vk/blob/feat/dual-gpu/lsfg-vk-common/src/vulkan/image.cpp) trata modifiers e descritores. O fork apresenta testes em Mesa. Os números daqui vêm das duas NVIDIA locais.

A PoC consulta as duas placas e mantém a swapchain na GPU A. A implementação é independente. Não foram incorporados código ou shaders do fork (arquivos com SPDX GPL-3.0-or-later) ou do [projeto oficial](https://lsfg-vk.dev/) (site com indicação CC BY-NC-ND 4.0). Não há carregamento de DLL, camada LSFG ou geração de frames.

## Como o transporte funciona

1. B desenha um triângulo de tela inteira em uma imagem local ótima. A cor, os gradientes, o xadrez, as barras móveis e o número de sete dígitos dependem do ID do frame.
2. A aplicação cruza as listas de [modifiers DRM](https://docs.vulkan.org/refpages/latest/refpages/source/VK_EXT_image_drm_format_modifier.html) por formato, valor e número de planos. Confere separadamente `TRANSFER_DST` em B e `TRANSFER_SRC` em A, dimensão, tiling, tipo de handle, compatibilidade e capacidades de exportar e importar. Em GBM os dois lados precisam importar. Cada combinação usa apenas os usos necessários.
3. O exportador pede um modifier por vez, consulta o valor escolhido e lê offsets e pitches dos aspectos MEMORY_PLANE. O importador recebe o layout explícito. Para uma camada 2D, os campos size, arrayPitch e depthPitch desse layout são zerados. A alocação é dedicada, ligada no offset zero e precisa satisfazer os requisitos de tamanho. O alinhamento e os planos aparecem no log. O GBM verifica o nó aberto e só aceita planos no mesmo BO.
4. Cada FD importado exige `requisitos.memoryTypeBits & propriedadesDoFD.memoryTypeBits` diferente de zero. A aplicação escolhe um tipo entre os bits elegíveis. Uma falha libera todos os recursos daquela tentativa. O driver assume o FD após importação bem-sucedida. As alocações e os objetos de memória duram três slots reutilizáveis, sem exportação de memória no loop.
5. B grava o recurso compartilhado e libera a posse. A adquire, lê para sua imagem local e libera a posse para o próximo uso. Entre GPUs, as barreiras usam [FOREIGN_EXT](https://docs.vulkan.org/spec/latest/chapters/synchronization.html) e as imagens cruzam a fronteira em GENERAL. No controle de mesma GPU e driver usa-se EXTERNAL. Os dados fluem em um sentido.
6. O [SYNC_FD](https://docs.vulkan.org/refpages/latest/refpages/source/VkImportSemaphoreFdInfoKHR.html) leva um sinal binário pendente de B para A. O payload é temporário, consumido uma vez por espera. Há um FD **de sincronização** por frame. O valor especial −1 representa sinal concluído. Um observador espera a fence de A e confirma a de B antes de liberar o slot. O modo CPU aguarda B antes de submeter A. A espera global dos dispositivos ocorre no encerramento de cada caso.
7. A usa blit para a swapchain Wayland FIFO quando solicitada. O semáforo de aquisição pertence ao slot e o de apresentação pertence à imagem da swapchain. A capacidade de apresentação, os formatos, os usos e a extensão da superfície são consultados.

### Resultado por backend

| Caminho | Resultado entre placas |
|---|---|
| `dmabuf-native` | Seis modifiers NVIDIA comuns de `0x0300000000606015` a `0x0300000000606010` e exigência de memória dedicada. O primeiro passou no heap não local, tipo 0 de ambos os lados. |
| `dmabuf-linear` | Modifier DRM 0. B usou tipo 3 no heap de sistema e A tipo 0. A aplicação não mapeou a memória. |
| `dmabuf-buffer` | Mesmos tipos 3 e 0. Usa `vkCmdCopyImageToBuffer` e `vkCmdCopyBufferToImage` com dados compactos. |
| `gbm-dmabuf` | BO com modifier explícito, sem exigir uso como render target. O linear funcionou com tipo 0 nas duas placas. O BO nativo local era rejeitado pela outra placa. |
| `host-visible` | Dois mapeamentos coerentes independentes, tipo 3 nas duas GPUs. Único backend com cópia de pixels pela CPU. |
| `auto` | Selecionou o nativo nos testes das duas direções. Escolhe por prioridade e disponibilidade, sem cronometrar uma competição entre os backends. |

Em 4K RGBA8 nativo, B forneceu pitch 15.360, offset zero, alocação de 35.389.440 bytes e alinhamento de 1.024. O tipo 1 de VRAM era exportável. Na outra placa, `vkGetMemoryFdPropertiesKHR` retornou sucesso com `fdBits=0`. A tentativa `--device-local-only` falhou de forma controlada, código 2 e zero erros de validação. No controle com dois VkDevice na mesma placa o tipo 1 funcionou. Ao exportar via tipo 0 no heap 1 não local, a máscara do FD passou a `0x11`. A imagem exigia `0x3`, dando `0x1`, o bit válido do tipo 0. Uma máscara vazia nunca é convertida em índice zero.

**Limite da especificação.** A tabela de compatibilidade não restringe UUIDs para DMA-BUF, mas o texto dos VUIDs [00668](https://docs.vulkan.org/refpages/latest/refpages/source/VkImportMemoryFdInfoKHR.html) e [00644](https://docs.vulkan.org/refpages/latest/refpages/source/VkMemoryAllocateInfo.html) ainda impõe condições sobre o dispositivo físico de origem e sobre handles gerados por Vulkan. A troca entre dispositivos físicos é experimental. O sucesso dos testes no driver 621.73.07 e a ausência de erros da camada não estabelecem conformidade portátil ou suporte futuro.

## Medições de transporte

Séries de 3.000 frames RGBA8 por linha, 3840×2160, sem apresentação, sem checksum e sem validação. Durações em ms. Não houve descarte de amostras de aquecimento.

| B → A | Backend | Média | Mediana | P95 | P99 | Mín. | Máx. |
|---|---|---:|---:|---:|---:|---:|---:|
| 1 → 0 | Nativo | 3,849 | 3,848 | 3,864 | 3,869 | 3,832 | 3,937 |
| 0 → 1 | Nativo | 4,056 | 4,030 | 4,107 | 4,759 | 4,020 | 7,146 |
| 1 → 0 | Buffer | 3,856 | 3,685 | 4,619 | 6,758 | 3,678 | 9,406 |
| 0 → 1 | Buffer | 3,757 | 3,699 | 3,946 | 4,696 | 3,695 | 10,237 |

| B → A | Backend | Setup ms | Gravar B ms | Copiar A ms | Fim a fim ms | FPS | GB/s úteis | CPU % de um núcleo |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| 1 → 0 | Nativo | 7,51 | 2,439 | 1,409 | 7,651 | 390,81 | 12,97 | 81,79 |
| 0 → 1 | Nativo | 7,59 | 1,242 | 2,814 | 8,697 | 344,35 | 11,42 | 38,93 |
| 1 → 0 | Buffer | 11,43 | 2,504 | 1,352 | 7,848 | 381,41 | 12,65 | 88,40 |
| 0 → 1 | Buffer | 10,44 | 1,261 | 2,497 | 7,568 | 395,70 | 13,13 | 44,05 |

As quatro médias de cópia ficaram na faixa experimental aceitável, abaixo de 5 ms. As séries não atingiram as metas médias de 3 ou 2 ms. Vários máximos passam de 5 ms. O custo de renderizar o padrão foi cerca de 0,081 ms. O processo ainda consome CPU para submissões, esperas e telemetria. Em cada GPU, o consumo médio reportado nos heaps locais foi 96,19 MiB nesses testes.

### Matriz curta e baseline

Cada célula mostra a média de 120 frames em ms. As quatro primeiras colunas de transporte somam as cópias GPU. A última mede **apenas** o `memcpy` da CPU. As colunas não medem a mesma etapa.

| B → A | Resolução | Nativo | Linear | Buffer | GBM | CPU do baseline |
|---|---|---:|---:|---:|---:|---:|
| 1 → 0 | 1080p | 0,95 | 1,13 | 0,92 | 1,15 | 15,86 |
| 1 → 0 | 1440p | 1,71 | 2,02 | 1,67 | 2,03 | 27,93 |
| 1 → 0 | 2160p | 16,53 | 4,53 | 3,70 | 4,55 | 68,04 |
| 0 → 1 | 1080p | 1,01 | 1,35 | 0,92 | 1,36 | 15,79 |
| 0 → 1 | 1440p | 1,79 | 2,40 | 1,65 | 2,41 | 28,40 |
| 0 → 1 | 2160p | 9,16 | 5,41 | 3,73 | 5,41 | 68,32 |

O nativo oscilou especialmente na matriz curta a 4K. Essa diferença entre séries não foi isolada causalmente. No mesmo ensaio de 120 frames de 1 para 0, o tempo médio até a fence de A foi 88,21 ms para host-visible e 7,62 ms para buffer. Para investigar variação, repetir com ordem alternada, mantendo a mesma resolução e registrando clocks e carga sem modificar perfis.

### NVLink, PCIe e RAM

O [nvidia-smi](https://docs.nvidia.com/deploy/nvidia-smi/) indicou NV4, quatro links ativos de 14,062 GB/s por GPU e P2P de leitura e escrita disponível. Os dados históricos de CUDA P2P fornecidos pelo usuário não foram repetidos. O Nsight Systems não estava disponível no PATH.

Os [campos NVML](https://docs.nvidia.com/deploy/nvml-api/latest/api/group__nvmlFieldValueEnums.html) de dados NVLink Tx/Rx tiveram delta **0 KiB** nas duas GPUs em cada série longa. `nvidia-smi nvlink -gt d` também indicou zero por link antes e depois. O payload de cada série tem 99,53 GB decimais. No nativo 1 → 0 houve 106,39 GB de saída PCIe em B e 115,73 GB de entrada em A. No buffer 1 → 0 houve 106,54 e 106,80 GB. O heap não local e esses contadores sustentam a interpretação de trânsito pela RAM e PCIe. Não há evidência de uso da ponte nesses testes.

Os contadores são por GPU e podem incluir protocolo e outros processos. A amostragem em thread própria evita bloquear o loop com medições de vazão do driver. Os campos PCIe de 32 bits são acumulados com correção de uma volta por intervalo nominal de 50 ms. Atrasos longos, múltiplas voltas ou resets dos contadores podem prejudicar a estimativa. Um campo indisponível é omitido.

<a id="nvlink-com-cuda"></a>
### NVLink com CUDA

Cada placa exporta a própria memória local por `OPAQUE_FD` e a importa no CUDA **da mesma placa**, o que respeita a exigência de UUIDs iguais. O CUDA faz a cópia entre as placas:

`imagem B → buffer Vulkan em B → NVLink → buffer CUDA nativo em A → buffer Vulkan em A → imagem A`

O buffer nativo em A é necessário neste driver. Num teste isolado com 60 cópias de um frame 4K, repetido nos dois sentidos:

| Origem → destino | GB/s | Rota segundo os contadores |
|---|---:|---|
| CUDA → CUDA | 52–53 | NVLink |
| Vulkan → CUDA | 52–53 | NVLink |
| CUDA → Vulkan | 52–53 | NVLink |
| Vulkan → Vulkan | 7,9–8,0 | PCIe |

O último caso retorna sucesso, sem aviso. Não encontramos documentação que explique essa escolha de rota. Por isso o backend compara os contadores NVLink com o volume copiado, na inicialização e no fim da execução. Sem NVML, registra `unverified`.

A sincronização usa um semáforo timeline por placa. B sinaliza n, o CUDA de B espera n e copia, o CUDA de A espera o evento da cópia e sinaliza n para a fila Vulkan de A. A CPU só enfileira. `--sync cpu` troca isso por esperas na CPU.

Séries de 3.000 frames RGBA8 4K, sem WSI, medidas na mesma sessão. Médias em ms:

| B → A | Backend | Gravar B | Travessia | Buffer em A | Copiar A | Soma | P99 | Fim a fim | FPS |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 → 0 | cuda-nvlink | 0,705 | 0,635 | 0,088 | 0,699 | 2,128 | 2,337 | 3,487 | 858,2 |
| 0 → 1 | cuda-nvlink | 0,706 | 0,635 | 0,086 | 0,697 | 2,124 | 2,292 | 3,528 | 848,2 |
| 1 → 0 | dmabuf-buffer | 2,517 | – | – | 1,273 | 3,790 | 4,795 | 7,915 | 378,4 |
| 0 → 1 | dmabuf-buffer | 1,231 | – | – | 2,492 | 3,722 | 4,688 | 7,560 | 396,2 |

Nas duas séries `cuda-nvlink` os contadores marcaram 97.200.000 KiB em B Tx e em A Rx, igual ao volume dos frames. O custo está na inicialização, cerca de 220 ms contra 11 ms, e em um buffer adicional por slot em A.

**Efeito da ordem na matriz.** Em `--benchmark-all` com 120 frames, a soma em 4K subiu para 5,1–5,8 ms quando `cuda-nvlink` rodou logo após `host-visible`. Isolado, na mesma matriz e com os mesmos 120 frames, ficou em 2,1–2,2 ms. O baseline mantém as GPUs quase ociosas, e foram observados clocks de memória de 810 MHz durante a matriz. É compatível com clocks reduzidos no início do caso seguinte, sem prova causal. O mesmo pode ter afetado a matriz curta anterior, em que `dmabuf-native` era o primeiro. Para comparar backends, use séries longas ou um backend por execução.

**Largura PCIe.** A GPU `0000:83:00.0` opera em x8, limite da porta em que está ligada, e a `0000:41:00.0` em x16. Isso é coerente com os cerca de 2,5 ms do lado da primeira e 1,25 ms do lado da segunda nos caminhos por RAM.

<a id="ida-e-volta"></a>
### Ida e volta para geração de frames

`--round-trip N` modela um gerador de frames na segunda placa. A GPU do jogo renderiza e envia um frame, a outra produz N frames e eles retornam. O gerador é um substituto que copia a entrada e marca cada saída com frame e índice. Não há interpolação.

`imagem G → NVLink → staging em P → imagem P → N imagens P → NVLink → staging em G → N imagens G`

As imagens usam tiling ótimo e `OPAQUE_FD` dentro da mesma placa, e o CUDA as acessa como arrays. Isso dispensa as cópias entre imagem e buffer do `cuda-nvlink`. A regra da rota se repete com imagens. Num teste isolado em 4K, imagem Vulkan para memória CUDA da outra placa levou 0,63 ms por NVLink, e imagem Vulkan para imagem Vulkan levou 4,2 ms por PCIe.

Médias em ms de 2.000 frames reais, um por vez, sem WSI. Ida e volta somam o cruzamento e a gravação na imagem de destino. O acréscimo é o tempo total menos a renderização e o gerador substituto, incluindo esperas e submissões.

| Jogo → gerador | Quadro | N | Ida | Volta | Acréscimo | P99 |
|---|---|---:|---:|---:|---:|---:|
| 0 → 1 | 4K rgba8 | 1 | 0,73 | 0,83 | 2,79 | 5,43 |
| 0 → 1 | 4K rgba8 | 2 | 0,72 | 1,43 | 2,74 | 3,15 |
| 0 → 1 | 4K rgba8 | 3 | 0,72 | 2,14 | 3,55 | 4,00 |
| 1 → 0 | 4K rgba8 | 1 | 0,84 | 0,72 | 2,87 | 5,77 |
| 1 → 0 | 4K rgba8 | 2 | 0,72 | 1,43 | 2,71 | 3,10 |
| 1 → 0 | 4K rgba8 | 3 | 0,72 | 2,18 | 3,58 | 4,05 |
| 0 → 1 | 1440p rgba8 | 2 | 0,33 | 0,64 | 1,44 | 1,65 |
| 0 → 1 | 1080p rgba8 | 2 | 0,19 | 0,37 | 1,01 | 1,24 |
| 0 → 1 | 4K rgba16f | 2 | 1,43 | 2,84 | 5,02 | 5,50 |

Os contadores NVLink confirmaram o volume completo nos dois sentidos em todas as linhas. Com N = 1 houve mais variação, com medianas de 2,29 e 2,05 ms e P95 de 4,67 e 5,29 ms, sem causa isolada.

**O que este teste não mostra.** Não mede o tempo do LSFG, a carga de um jogo real, a apresentação, o ritmo entre frames ou a sobreposição de vários frames reais. Também espera todos os N frames antes de liberar o primeiro. Uma camada real poderia apresentar o primeiro assim que chegasse.

### Apresentação e integridade

- A validação de sincronização e integridade passou nos 48 casos de `scripts/validate.sh` com WSI habilitado, oito frames por caso. Inclui quatro formatos, cinco backends e os dois sentidos em 653×371, mais controles de CPU, auto 4K, Wayland e mesma placa. Um teste adicional com seleção PCI passou em 32 frames RGBA8 4K.
- Com o backend `cuda-nvlink` e o modo de ida e volta incluídos, `scripts/validate.sh` passou em 68 casos com WSI e zero erros de validação. São 14 casos do backend, com quatro formatos, 4K, `--sync cpu` e Wayland, e 6 de ida e volta, com `rgba8`, `rgba16f` e 4K, nos dois sentidos. Cada frame devolvido é comparado byte a byte com o esperado. Uma compilação Clang com AddressSanitizer e UndefinedBehaviorSanitizer passou em 12 frames com checksum em cada modo, com a detecção de vazamentos desligada.
- Os 30 casos Wayland de nove frames cada passaram com `VK_LAYER_KHRONOS_validation` e validação de sincronização. O teste de desempenho FIFO separado, com 240 frames nativos de 1 para 0, transportou 4K e apresentou em 1280×720. Mediu 138,91 FPS, 7,027 ms em acquire, 0,039 ms na chamada de present e 9,602 ms até a fence em média.
- O checksum com FNV-1a, comparação byte a byte e leitura do ID cobre as imagens locais antes da apresentação. Detecta partes de frames antigos, dados divergentes e pitch incorreto. Não verifica a saída física do monitor, tearing após a composição, fidelidade HDR ou latência até o fóton. Se a swapchain ficar obsoleta, o caso termina com o VkResult e requer nova execução.
- GCC Release e Clang Debug com AddressSanitizer e UndefinedBehaviorSanitizer passaram nos três testes do CTest. A compilação Clang também verificou a configuração sem GBM e NVML. Os shaders passaram em `spirv-val`. O script Python conferiu os pares JSON/CSV, inclusive o erro esperado na restrição a VRAM.

<a id="como-ler-as-metricas"></a>
## Como ler as métricas

- `transport_setup_ms` mede o setup único do transporte, com consultas, tentativas, alocações e exportações/importações dos três slots. A criação dos dispositivos e da swapchain fica de fora.
- `gpu_render_ms`, `gpu_b_pack_ms`, `gpu_a_local_copy_ms` e `gpu_blit_ms` usam pools por dispositivo e slot. Após a fence, cada diferença usa os bits válidos da fila e o período do próprio dispositivo. `gpu_transfer_ms` soma as durações de B e A para o mesmo frame. Não se subtraem timestamps entre GPUs. A cópia para a imagem local de A inclui a leitura do recurso compartilhado. Não é possível isolar o tempo físico do barramento com essas queries.
- `sync_cpu_ms` mede a entrega do SYNC_FD ou a espera pela fence de B. No segundo caso inclui tempo de GPU. `slot_wait_ms` mostra a espera para reutilizar o slot. `cpu_copy_ms` só existe no baseline.
- `end_to_end_ms` usa relógio monotônico desde o início da gravação de B após obter o slot até a observação da fence de A em outra thread. Inclui trabalho enfileirado. `present_ms` é a duração de `vkQueuePresentKHR` na CPU. O compositor pode exibir mais tarde.
- `throughput_fps` e `effective_gb_s` usam o tempo total e contam cada frame útil uma vez. O pipeline sobrepõe frames distintos. `instant_fps`, `instant_gb_s` e `completion_interval_ms` são derivados dos intervalos entre conclusões observadas. Não usar a média dos inversos como vazão global.
- `process_cpu_pct` usa tempo de CPU do processo dividido pelo tempo de parede. 100% equivale a um núcleo. `cpu_pct` e os campos de VRAM são amostras periódicas. A VRAM usa heapUsage da extensão de orçamento de memória e representa estimativa de consumo local do processo.
- Cada série registra quantidade, média, mediana, P95, P99, mínimo e máximo. Percentis usam interpolação linear. Valores únicos como setup ou vazão global têm contagem 1. Os tempos medidos não são garantias de desempenho.
