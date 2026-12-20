@extends('layouts.app')

@section('title', 'Dashboard - Smart Posture Monitor')

@section('content')

    {{-- Status perangkat --}}
    <div class="mb-6">
        <div class="card p-6">
            <div class="flex flex-col gap-4 sm:flex-row sm:items-center sm:justify-between">
                <div class="flex items-start gap-4">
                    <div class="flex h-12 w-12 shrink-0 items-center justify-center rounded-2xl bg-primary-50 text-primary-600 dark:bg-primary-950/60">
                        <i data-lucide="Radar" class="h-6 w-6"></i>
                    </div>
                    <div>
                        <small class="text-xs font-semibold uppercase tracking-wide text-slate-500 dark:text-slate-400">Perangkat Aktif</small>
                        <h2 class="mt-1 text-lg font-bold text-slate-900 dark:text-white">{{ $device?->name ?? 'Belum ada perangkat' }}</h2>
                        <p class="text-sm text-slate-500 dark:text-slate-400">ID: {{ $device?->device_id ?? '-' }}</p>
                    </div>
                </div>

                <span id="onlineStatus"
                      class="badge {{ $isOnline ? 'bg-emerald-100 text-emerald-700 dark:bg-emerald-950/60 dark:text-emerald-300' : 'bg-slate-100 text-slate-500 dark:bg-slate-800 dark:text-slate-400' }}">
                    <span class="relative flex h-2 w-2">
                        <span class="absolute inline-flex h-full w-full animate-ping rounded-full bg-current opacity-75"></span>
                        <span class="relative inline-flex h-2 w-2 rounded-full bg-current"></span>
                    </span>
                    {{ $isOnline ? 'Online' : 'Offline' }}
                </span>
            </div>
        </div>
    </div>

    {{-- Statistik sensor: kemiringan, arah, status + timer --}}
    <div class="mb-6 grid gap-4 md:grid-cols-3">
        <div class="card p-6">
            <div class="flex items-center justify-between">
                <span class="text-sm font-semibold text-slate-500 dark:text-slate-400">Kemiringan Badan</span>
                <div class="flex h-10 w-10 items-center justify-center rounded-xl bg-primary-50 text-primary-600 dark:bg-primary-950/60">
                    <i data-lucide="Gauge" class="h-5 w-5"></i>
                </div>
            </div>
            <div class="mt-4 text-3xl font-bold tracking-tight text-slate-900 dark:text-white" id="tiltValue">—</div>
            <p class="mt-1 text-sm text-slate-500 dark:text-slate-400" id="tiltNote">Dari posisi tegak</p>
        </div>

        <div class="card p-6">
            <div class="flex items-center justify-between">
                <span class="text-sm font-semibold text-slate-500 dark:text-slate-400">Arah Condong</span>
                <div id="dirArrow" class="flex h-10 w-10 items-center justify-center rounded-xl bg-indigo-50 text-indigo-600 transition-transform duration-500 dark:bg-indigo-950/60">
                    <i data-lucide="ArrowUp" class="h-5 w-5"></i>
                </div>
            </div>
            <div class="mt-4 text-2xl font-bold tracking-tight text-slate-900 dark:text-white" id="dirText">—</div>
            <p class="mt-1 text-sm text-slate-500 dark:text-slate-400">Ke mana badan condong (panah: atas = depan)</p>
        </div>

        <div class="card p-6">
            <div class="flex items-center justify-between">
                <span class="text-sm font-semibold text-slate-500 dark:text-slate-400">Status Postur</span>
                <div class="flex h-10 w-10 items-center justify-center rounded-xl bg-amber-50 text-amber-600 dark:bg-amber-950/60">
                    <i data-lucide="AlertTriangle" class="h-5 w-5"></i>
                </div>
            </div>
            <div class="mt-4 text-2xl font-bold tracking-tight text-slate-900 dark:text-white" id="postureStatus">Belum ada data</div>
            <p class="mt-1 text-sm text-slate-500 dark:text-slate-400" id="postureNote">Menunggu data perangkat</p>
            <div id="timerWrap" class="mt-3 hidden">
                <div class="h-2 w-full overflow-hidden rounded-full bg-slate-200 dark:bg-slate-700">
                    <div id="timerBar" class="h-2 rounded-full bg-amber-500 transition-all duration-500" style="width: 0%"></div>
                </div>
            </div>
        </div>
    </div>

    {{-- Kontrol perangkat (dikirim lewat MQTT ke unit depan, lalu ESP-NOW ke unit belakang) --}}
    <div class="card mb-6 p-6">
        <h3 class="text-base font-semibold text-slate-900 dark:text-white">Kontrol Perangkat</h3>
        <p class="mt-1 text-sm text-slate-500 dark:text-slate-400">Perintah dikirim ke sabuk lewat MQTT.</p>

        <div class="mt-4 flex flex-wrap items-end gap-3">
            <button id="btnCalibrate" type="button" class="rounded-xl bg-primary-600 px-4 py-2 text-sm font-semibold text-white hover:bg-primary-700">Kalibrasi (duduk tegak)</button>
            <button id="btnBuzzer" type="button" class="rounded-xl bg-slate-200 px-4 py-2 text-sm font-semibold text-slate-800 hover:bg-slate-300 dark:bg-slate-700 dark:text-white">Tes Buzzer</button>
            <button id="btnOrient" type="button" class="rounded-xl bg-slate-200 px-4 py-2 text-sm font-semibold text-slate-800 hover:bg-slate-300 dark:bg-slate-700 dark:text-white">Orientasi sensor (2 langkah)</button>
            <button id="btnMute" type="button" class="rounded-xl bg-slate-200 px-4 py-2 text-sm font-semibold text-slate-800 hover:bg-slate-300 dark:bg-slate-700 dark:text-white">Mute buzzer</button>
            <button id="btnUnmute" type="button" class="rounded-xl bg-slate-200 px-4 py-2 text-sm font-semibold text-slate-800 hover:bg-slate-300 dark:bg-slate-700 dark:text-white">Unmute buzzer</button>

            <label class="text-sm text-slate-600 dark:text-slate-300">Batas miring (10–40°)
                <input id="inAngle" type="number" min="10" max="40" value="{{ (int) ($device?->angle_threshold ?? 20) }}" class="mt-1 block w-24 rounded-lg border border-slate-300 px-2 py-1.5 dark:border-slate-600 dark:bg-slate-800">
            </label>
            <label class="text-sm text-slate-600 dark:text-slate-300">Waktu tahan (3–120 dtk)
                <input id="inDuration" type="number" min="3" max="120" value="{{ (int) ($device?->duration_threshold ?? 10) }}" class="mt-1 block w-24 rounded-lg border border-slate-300 px-2 py-1.5 dark:border-slate-600 dark:bg-slate-800">
            </label>
            <button id="btnThreshold" type="button" class="rounded-xl bg-primary-600 px-4 py-2 text-sm font-semibold text-white hover:bg-primary-700">Simpan Pengaturan</button>
        </div>

        <p id="commandInfo" class="mt-3 text-sm text-slate-500 dark:text-slate-400"></p>
        <p class="mt-2 text-xs text-slate-500 dark:text-slate-400">
            Orientasi sensor: (1) duduk tegak dan diam 2 detik, (2) condongkan badan ke depan sekitar 25° lalu diam 2 detik.
            Langkahnya tampil di LCD dan di kartu Status. Lakukan sekali setiap sensor dipasang ulang.
        </p>
    </div>

    {{-- Grafik & riwayat --}}
    <div class="grid gap-6 lg:grid-cols-2">
        <div class="card p-6" id="grafik">
            <div class="mb-6 flex items-start justify-between">
                <div>
                    <h3 class="text-base font-semibold text-slate-900 dark:text-white">Grafik Monitoring Sensor</h3>
                    <p class="mt-1 text-sm text-slate-500 dark:text-slate-400">Sudut miring dari posisi tegak (garis merah putus-putus = batas alarm)</p>
                </div>
                <span class="badge bg-primary-50 text-primary-700 dark:bg-primary-950/60 dark:text-primary-300">
                    {{ $readings->count() }} data
                </span>
            </div>

            <div class="h-[300px]">
                <canvas id="postureChart"></canvas>
            </div>
        </div>

        <div class="card p-6" id="riwayat">
            <div class="mb-6 flex items-center justify-between">
                <h3 class="text-base font-semibold text-slate-900 dark:text-white">Riwayat Kejadian Postur</h3>
                <a href="{{ route('history') }}" class="inline-flex items-center gap-1.5 text-sm font-semibold text-primary-600 transition-colors hover:text-primary-700 dark:text-primary-400">
                    Lihat semua
                    <i data-lucide="ArrowRight" class="h-4 w-4"></i>
                </a>
            </div>

            <div class="overflow-x-auto">
                <table class="w-full text-left text-sm">
                    <thead>
                        <tr class="border-b border-slate-200 text-xs uppercase tracking-wide text-slate-500 dark:border-slate-800 dark:text-slate-400">
                            <th class="py-3 pr-4 font-semibold">Waktu</th>
                            <th class="py-3 pr-4 font-semibold">Sudut</th>
                            <th class="py-3 pr-4 font-semibold">Arah</th>
                            <th class="py-3 font-semibold">Durasi</th>
                        </tr>
                    </thead>
                    <tbody id="eventTable">
                        @forelse($events as $event)
                            <tr class="border-b border-slate-100 last:border-0 dark:border-slate-800/60">
                                <td class="py-3 pr-4 text-slate-600 dark:text-slate-300">
                                    {{ $event->started_at?->timezone('Asia/Jakarta')->format('d/m/Y H:i:s') }}
                                </td>
                                <td class="py-3 pr-4 font-medium text-slate-900 dark:text-white">{{ $event->angle }}°</td>
                                <td class="py-3 pr-4 text-slate-600 dark:text-slate-300">{{ $event->direction }}</td>
                                <td class="py-3 text-slate-600 dark:text-slate-300">{{ $event->duration }} detik</td>
                            </tr>
                        @empty
                            <tr>
                                <td colspan="4" class="py-8 text-center text-sm text-slate-500 dark:text-slate-400">Belum ada riwayat kejadian.</td>
                            </tr>
                        @endforelse
                    </tbody>
                </table>
            </div>
        </div>
    </div>

@endsection

@push('scripts')
<script>
    document.addEventListener('DOMContentLoaded', function () {
        const D2R = Math.PI / 180;
        const cfg = {
            angle: {{ (float) ($device?->angle_threshold ?? 20) }},
            duration: {{ (int) ($device?->duration_threshold ?? 10) }}
        };
        const LURUS = 5;   // di bawah 5 derajat dianggap lurus (sama dengan firmware)
        const initialReadings = @json($readings);
        const initialLatest = @json($latest);
        const initialOnline = @json((bool) $isOnline);

        const NAMA_ARAH = ['Depan', 'Serong Kanan-Depan', 'Kanan', 'Serong Kanan-Belakang',
                           'Belakang', 'Serong Kiri-Belakang', 'Kiri', 'Serong Kiri-Depan'];
        const WARNA = {
            hijau: 'text-emerald-600 dark:text-emerald-400',
            kuning: 'text-amber-600 dark:text-amber-400',
            merah: 'text-rose-600 dark:text-rose-400',
            biru: 'text-primary-600 dark:text-primary-400',
            abu: 'text-slate-500 dark:text-slate-400'
        };
        const BAR = { kuning: 'bg-amber-500', merah: 'bg-rose-500', biru: 'bg-primary-500' };

        // Sudut miring total dari tegak, dihitung dari pitch dan roll bila data lama belum menyimpan 'tilt'
        function tiltOf(r) {
            if (r.tilt !== null && r.tilt !== undefined) return Number(r.tilt);
            const p = Number(r.pitch) * D2R, q = Number(r.roll) * D2R;
            return Math.acos(Math.max(-1, Math.min(1, Math.cos(p) * Math.cos(q)))) / D2R;
        }
        // Arah condong 0-360 derajat (0 = depan, 90 = kanan), rumus sama dengan firmware
        function bearingOf(r) {
            const p = Number(r.pitch) * D2R, q = Number(r.roll) * D2R;
            return (Math.atan2(Math.cos(p) * Math.sin(q), Math.sin(p)) / D2R + 360) % 360;
        }
        function arahOf(r, tilt) {
            return tilt < LURUS ? 'Lurus' : NAMA_ARAH[Math.round(bearingOf(r) / 45) % 8];
        }

        function setStatus(title, warna, note, pct, warnaBar) {
            const el = document.getElementById('postureStatus');
            el.textContent = title;
            el.className = 'mt-4 text-2xl font-bold tracking-tight ' + WARNA[warna];
            document.getElementById('postureNote').textContent = note;

            const wrap = document.getElementById('timerWrap');
            const bar = document.getElementById('timerBar');
            if (pct === null) {
                wrap.classList.add('hidden');
            } else {
                wrap.classList.remove('hidden');
                bar.className = 'h-2 rounded-full transition-all duration-500 ' + BAR[warnaBar || 'kuning'];
                bar.style.width = Math.max(0, Math.min(100, pct)) + '%';
            }
        }

        function renderLatest(latest, busy, online) {
            const tiltEl = document.getElementById('tiltValue');
            const tiltNote = document.getElementById('tiltNote');
            const dirText = document.getElementById('dirText');
            const arrow = document.getElementById('dirArrow');

            if (latest) {
                const tilt = tiltOf(latest);
                tiltEl.textContent = tilt.toFixed(1) + '°';
                tiltNote.textContent = tilt >= cfg.angle
                    ? 'Melewati batas ' + cfg.angle + '°'
                    : 'Dari posisi tegak (batas ' + cfg.angle + '°)';
                dirText.textContent = arahOf(latest, tilt);
                arrow.style.transform = 'rotate(' + (tilt < LURUS ? 0 : bearingOf(latest)) + 'deg)';
                arrow.style.opacity = tilt < LURUS ? 0.4 : 1;
            } else {
                tiltEl.textContent = '—';
                dirText.textContent = '—';
            }

            if (!online) {
                setStatus('Perangkat Offline', 'abu', latest ? 'Menampilkan data terakhir yang diterima' : 'Belum ada data', null);
                return;
            }

            if (busy) {
                const pct = Math.round(busy.progress);
                if (busy.mode === 'orientation_1') {
                    setStatus('Orientasi 1/2', 'biru', 'Duduk tegak dan diam 2 detik (' + pct + '%)', busy.progress, 'biru');
                } else if (busy.mode === 'orientation_2') {
                    setStatus('Orientasi 2/2', 'biru',
                        'Condongkan badan ke DEPAN ±25° lalu diam. Sudut sekarang ' + Math.round(busy.angle) + '° (' + pct + '%)',
                        busy.progress, 'biru');
                } else {
                    setStatus('Kalibrasi', 'biru', 'Duduk tegak dan diam (' + pct + '%)', busy.progress, 'biru');
                }
                return;
            }

            if (!latest) {
                setStatus('Belum ada data', 'abu', 'Menunggu data perangkat', null);
                return;
            }

            const hold = Number(latest.hold || 0);
            if (latest.status === 'warning') {
                setStatus('Membungkuk', 'merah', 'Alarm aktif: sudah ' + Math.round(hold) + ' detik melewati batas', 100, 'merah');
            } else if (latest.status === 'starting') {
                setStatus('Mulai Membungkuk', 'kuning',
                    'Timer ' + Math.round(hold) + ' / ' + cfg.duration + ' detik, alarm berbunyi saat penuh',
                    (hold / cfg.duration) * 100, 'kuning');
            } else {
                setStatus('Normal', 'hijau', 'Postur baik (batas ' + cfg.angle + '° selama ' + cfg.duration + ' detik)', null);
            }
        }

        const labelOf = item => new Date(item.recorded_at).toLocaleTimeString('id-ID');

        let lastReadingId = initialReadings.length
            ? initialReadings[initialReadings.length - 1].id
            : null;

        const chart = new Chart(document.getElementById('postureChart'), {
            type: 'line',
            data: {
                labels: initialReadings.map(labelOf),
                datasets: [
                    {
                        label: 'Sudut miring (°)',
                        data: initialReadings.map(item => Number(tiltOf(item).toFixed(1))),
                        borderColor: '#2563eb',
                        backgroundColor: '#2563eb22',
                        fill: true,
                        tension: 0.3
                    },
                    {
                        label: 'Batas alarm',
                        data: initialReadings.map(() => cfg.angle),
                        borderColor: '#ef4444',
                        borderDash: [6, 4],
                        pointRadius: 0,
                        fill: false
                    }
                ]
            },
            options: {
                responsive: true,
                maintainAspectRatio: false,
                scales: {
                    x: { grid: { color: '#edf1f5' } },
                    y: { grid: { color: '#edf1f5' }, beginAtZero: true, suggestedMax: 30 }
                },
                plugins: {
                    legend: {
                        position: 'top',
                        align: 'end',
                        labels: { usePointStyle: true, boxWidth: 8 }
                    }
                }
            }
        });

        renderLatest(initialLatest, null, initialOnline);

        async function updateDashboard() {
            try {
                const response = await fetch("{{ route('dashboard.data') }}", {
                    headers: { 'Accept': 'application/json' }
                });

                if (!response.ok) return;

                const result = await response.json();
                if (!result.device) return;

                if (result.angle_threshold) cfg.angle = result.angle_threshold;
                if (result.duration_threshold) cfg.duration = result.duration_threshold;

                const status = document.getElementById('onlineStatus');

                status.textContent = result.online ? 'Online' : 'Offline';
                status.className = result.online
                    ? 'badge bg-emerald-100 text-emerald-700 dark:bg-emerald-950/60 dark:text-emerald-300'
                    : 'badge bg-slate-100 text-slate-500 dark:bg-slate-800 dark:text-slate-400';

                renderLatest(result.latest, result.busy, result.online);

                if (result.latest && result.latest.id !== lastReadingId) {
                    const latest = result.latest;
                    lastReadingId = latest.id;

                    chart.data.labels.push(labelOf(latest));
                    chart.data.datasets[0].data.push(Number(tiltOf(latest).toFixed(1)));
                    chart.data.datasets[1].data.push(cfg.angle);

                    if (chart.data.labels.length > 20) {
                        chart.data.labels.shift();
                        chart.data.datasets.forEach(dataset => {
                            dataset.data.shift();
                        });
                    }

                    chart.update();
                }

                const eventTable = document.getElementById('eventTable');
                eventTable.innerHTML = result.events.length
                    ? result.events.map(event => `
                        <tr class="border-b border-slate-100 last:border-0 dark:border-slate-800/60">
                            <td class="py-3 pr-4 text-slate-600 dark:text-slate-300">${new Date(event.started_at).toLocaleString('id-ID')}</td>
                            <td class="py-3 pr-4 font-medium text-slate-900 dark:text-white">${event.angle}°</td>
                            <td class="py-3 pr-4 text-slate-600 dark:text-slate-300">${event.direction}</td>
                            <td class="py-3 text-slate-600 dark:text-slate-300">${event.duration} detik</td>
                        </tr>
                    `).join('')
                    : '<tr><td colspan="4" class="py-8 text-center text-sm text-slate-500 dark:text-slate-400">Belum ada riwayat kejadian.</td></tr>';

            } catch (error) {
                console.error('Gagal memperbarui dashboard:', error);
            }
        }

        async function kirimPerintah(body, pesanSukses) {
            const info = document.getElementById('commandInfo');
            info.textContent = 'Mengirim perintah...';

            try {
                const response = await fetch("{{ route('dashboard.command') }}", {
                    method: 'POST',
                    headers: {
                        'Content-Type': 'application/json',
                        'Accept': 'application/json',
                        'X-CSRF-TOKEN': '{{ csrf_token() }}'
                    },
                    body: JSON.stringify(body)
                });
                const data = await response.json();

                info.textContent = data.sukses
                    ? (pesanSukses || 'Perintah terkirim ke perangkat.')
                    : (data.pesan || data.message || 'Gagal mengirim perintah.');
            } catch (error) {
                info.textContent = 'Gagal menghubungi server.';
            }
        }

        document.getElementById('btnCalibrate').addEventListener('click', () => kirimPerintah({ command: 'calibrate' }));
        document.getElementById('btnBuzzer').addEventListener('click', () => kirimPerintah({ command: 'test_buzzer' }));
        document.getElementById('btnOrient').addEventListener('click',
            () => kirimPerintah({ command: 'orientation' }, 'Orientasi dimulai. Ikuti petunjuk di LCD dan kartu Status.'));
        document.getElementById('btnMute').addEventListener('click',
            () => kirimPerintah({ command: 'mute' }, 'Buzzer di-mute.'));
        document.getElementById('btnUnmute').addEventListener('click',
            () => kirimPerintah({ command: 'unmute' }, 'Buzzer diaktifkan kembali.'));
        document.getElementById('btnThreshold').addEventListener('click', () => kirimPerintah({
            command: 'set_threshold',
            angle: Number(document.getElementById('inAngle').value),
            duration: Number(document.getElementById('inDuration').value)
        }));

        setInterval(updateDashboard, 1000);
    });
</script>
@endpush
