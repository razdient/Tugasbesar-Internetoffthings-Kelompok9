<?php

namespace App\Console\Commands;

use Illuminate\Console\Attributes\Description;
use Illuminate\Console\Attributes\Signature;
use Illuminate\Console\Command;
use PhpMqtt\Client\MqttClient;
use PhpMqtt\Client\ConnectionSettings;
use App\Models\Device;
use App\Models\SensorReading;
use App\Models\PostureEvent;
use Carbon\Carbon;
use Illuminate\Support\Facades\Cache;

#[Signature('mqtt:subscribe')]
#[Description('Menerima data sensor dari MQTT Broker')]
class MqttSubscribe extends Command
{
    public function handle()
    {
        // Ambil konfigurasi MQTT
        $host = config('mqtt.host');
        $port = config('mqtt.port');
        $clientId = config('mqtt.client_id');

        // Coba menghubungkan ulang jika koneksi terputus
    while (true) {

    // Buat MQTT client baru
    $client = new MqttClient($host, $port, $clientId);

    // Atur koneksi MQTT
    $settings = (new ConnectionSettings)
        ->setConnectTimeout(config('mqtt.connect_timeout'));

    try {
            // Hubungkan Laravel ke MQTT Broker
            $client->connect($settings, true);

            $this->info("Terhubung ke MQTT Broker: {$host}:{$port}");

            // Subscribe topik data sensor
            // Topik format: smartposture/{device_id}/data
            $client->subscribe('smartposture/+/data', function ($topic, $message) {
                try {
                    // Tampilkan pesan asli untuk pemeriksaan
                    $this->line("PESAN DATA SENSOR: " . $message);

                    // Ubah JSON menjadi object PHP
                    $data = json_decode($message);

                    // Periksa format dan kelengkapan data
                    // Payload ESP32: {"sudut":25,"status":"Membungkuk"}
                    if (
                        !$data ||
                        !isset($data->sudut, $data->status) ||
                        !is_numeric($data->sudut) ||
                        !is_string($data->status) ||
                        trim($data->status) === ''
                    ) {
                        $this->warn("Data sensor tidak valid dari {$topic}");
                        return;
                    }

                    // Ambil ID perangkat dari topik MQTT
                    // Topik format: smartposture/{device_id}/data
                    $topicDeviceId = trim(explode('/', trim($topic, '/'))[1] ?? '');

                    if ($topicDeviceId === '') {
                        $this->warn("ID perangkat tidak ditemukan pada topik {$topic}");
                        return;
                    }

                    // Cari perangkat berdasarkan ID MQTT
                    $device = Device::where('device_id', $topicDeviceId)->first();

                    if (!$device) {
                        $this->warn("Perangkat {$topicDeviceId} belum terdaftar.");
                        return;
                    }

                    // Petakan status dari firmware ke enum status Laravel
                    // "Normal" -> "normal", "Membungkuk" -> "warning"
                    $statusKey = strtolower(trim($data->status));

                    // Status sementara (kalibrasi/orientasi): tidak masuk riwayat, hanya ditampilkan di dashboard
                    $busyMap = [
                        'orientasi 1/2' => 'orientation_1',
                        'orientasi 2/2' => 'orientation_2',
                        'kalibrasi' => 'calibration',
                    ];

                    if (isset($busyMap[$statusKey])) {
                        Cache::put("device_busy:{$device->id}", [
                            'mode' => $busyMap[$statusKey],
                            'progress' => is_numeric($data->hold ?? null) ? (float) $data->hold : 0.0,
                            'angle' => (float) $data->sudut,
                        ], now()->addSeconds(5));

                        $device->update(['last_seen_at' => now()]);
                        return;
                    }

                    // "Normal" -> normal, "Mulai Membungkuk" -> starting (timer berjalan), "Membungkuk" -> warning (alarm)
                    $statusMap = [
                        'normal' => 'normal',
                        'mulai membungkuk' => 'starting',
                        'membungkuk' => 'warning',
                    ];
                    $status = $statusMap[$statusKey] ?? null;

                    if ($status === null) {
                        $this->warn("Status tidak dikenal dari {$topic}: {$data->status}");
                        return;
                    }

                    // Ambil sudut dari payload ESP32 (derajat)
                    $angle = (float) $data->sudut;

                    // Simpan pembacaan sensor
                    SensorReading::create([
                        'device_id' => $device->id,
                        // Pitch = depan(+)/belakang(-), roll = kanan(+)/kiri(-).
                        // Jika firmware lama hanya mengirim 'sudut', pakai sudut itu sebagai pitch.
                        'pitch' => is_numeric($data->pitch ?? null) ? (float) $data->pitch : $angle,
                        'roll' => is_numeric($data->roll ?? null) ? (float) $data->roll : 0.0,
                        'tilt' => $angle,
                        'direction' => (isset($data->arah) && is_string($data->arah)) ? mb_substr(trim($data->arah), 0, 30) : null,
                        'hold' => is_numeric($data->hold ?? null) ? (float) $data->hold : null,
                        'status' => $status,
                        'recorded_at' => now(),
                    ]);

                    // Perbarui waktu terakhir perangkat aktif
                    $device->update([
                        'last_seen_at' => now(),
                    ]);

                    $this->info("Data sensor {$device->device_id} berhasil disimpan.");

                } catch (\Throwable $e) {
                    $this->error("Gagal menyimpan data sensor: " . $e->getMessage());
                }
            }, config('mqtt.qos'));

            // Subscribe topik kejadian membungkuk
            $client->subscribe('posture/+/event', function ($topic, $message) {
                try {
                    // Tampilkan pesan asli untuk pemeriksaan
                    $this->line("PESAN EVENT: " . $message);

                    // Ubah JSON menjadi object PHP
                    $data = json_decode($message);

                    // Periksa format dan kelengkapan data
                    if (
                    !$data ||
                    !isset(
                        $data->device_id,
                        $data->angle,
                        $data->direction,
                        $data->duration
                    ) ||
                    !is_string($data->device_id) ||
                    trim($data->device_id) === '' ||
                    !is_numeric($data->angle) ||
                    !is_numeric($data->duration) ||
                    !is_string($data->direction) ||
                    trim($data->direction) === '' ||
                    $data->duration < 0
                ) {
                    $this->warn("Event tidak valid dari {$topic}");
                    return;
                }

                    // Ambil ID perangkat dari topik MQTT
                    $topicDeviceId = explode('/', $topic)[1] ?? null;

                    // Cocokkan ID perangkat pada topik dan JSON
                    if ($topicDeviceId !== $data->device_id) {
                        $this->warn("ID perangkat pada topik dan JSON tidak cocok.");
                        return;
                    }

                    // Cari perangkat berdasarkan ID MQTT
                    $device = Device::where('device_id', $data->device_id)->first();

                    if (!$device) {
                        $this->warn("Perangkat {$data->device_id} belum terdaftar.");
                        return;
                    }
                    
                    // Periksa dan ubah timestamp
                    // timestamp opsional: ESP32 tidak punya jam. Bila tidak ada, waktu mulai = sekarang - durasi.
                    $startedAt = (isset($data->timestamp) && is_string($data->timestamp) && trim($data->timestamp) !== '')
                        ? Carbon::parse($data->timestamp)
                        : now()->subSeconds((int) $data->duration);

                    // Simpan kejadian membungkuk
                    PostureEvent::create([
                        'device_id' => $device->id,
                        'angle' => $data->angle,
                        'direction' => $data->direction,
                        'duration' => $data->duration,
                        'started_at' => $startedAt,
                    ]);

                    // Perbarui waktu terakhir perangkat aktif
                    $device->update([
                        'last_seen_at' => now(),
                    ]);

                    $this->info("Event posture {$device->device_id} berhasil disimpan.");

                } catch (\Throwable $e) {
                    $this->error("Gagal menyimpan event: " . $e->getMessage());
                }
            }, config('mqtt.qos'));

            // Tampilkan status subscriber
            $this->info('Menunggu pesan MQTT... Tekan Ctrl+C untuk berhenti.');

            // Jalankan proses penerimaan pesan
$client->loop(true);

// Putuskan koneksi jika loop berhenti normal
$client->disconnect();

} catch (\Throwable $e) {

    // Tampilkan penyebab koneksi terputus
    $this->error('Koneksi MQTT gagal: ' . $e->getMessage());
}

// Tunggu sebelum mencoba koneksi kembali
$this->warn('Mencoba menghubungkan kembali dalam 5 detik...');

sleep(5);

} // Akhir while
    }
}
