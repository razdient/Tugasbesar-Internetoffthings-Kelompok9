<?php

namespace App\Http\Controllers;

use Illuminate\Http\Request;
use Illuminate\Support\Facades\Cache;

class DashboardController extends Controller
{
    // Menampilkan halaman dashboard
    public function index(Request $request)
    {
        $devices = $request->user()->devices()->get();
        $device = $devices->first();

        $latest = $device
            ? $device->sensorReadings()->latest('recorded_at')->first()
            : null;

        $readings = $device
            ? $device->sensorReadings()
                ->latest('recorded_at')
                ->take(20)
                ->get()
                ->reverse()
                ->values()
            : collect();

        $events = $device
            ? $device->postureEvents()
                ->latest('started_at')
                ->take(10)
                ->get()
            : collect();

        $isOnline = $device?->last_seen_at
            && $device->last_seen_at->greaterThan(now()->subSeconds(10));

        return view('dashboard', compact(
            'devices',
            'device',
            'latest',
            'readings',
            'events',
            'isOnline'
        ));
    }

    // Mengirim data terbaru untuk pembaruan dashboard
    public function data(Request $request)
    {
        $device = $request->user()->devices()->first();

        if (!$device) {
            return response()->json(['device' => null]);
        }

        $latest = $device->sensorReadings()
            ->latest('recorded_at')
            ->first();

        $events = $device->postureEvents()
            ->latest('started_at')
            ->take(10)
            ->get();

        $isOnline = $device->last_seen_at
            && $device->last_seen_at->greaterThan(now()->subSeconds(10));

        return response()->json([
            'device' => $device->name,
            'device_id' => $device->device_id,
            'online' => (bool) $isOnline,
            'latest' => $latest,
            'events' => $events,
            'angle_threshold' => (float) $device->angle_threshold,
            'duration_threshold' => (int) $device->duration_threshold,
            // Status sementara saat kalibrasi/orientasi (diisi oleh mqtt:subscribe, kedaluwarsa 5 detik)
            'busy' => Cache::get("device_busy:{$device->id}"),
        ]);
    }

    // Tombol kontrol di dashboard (memakai sesi login, bukan token API)
    public function command(Request $request)
    {
        $device = $request->user()->devices()->first();

        if (!$device) {
            return response()->json(['sukses' => false, 'pesan' => 'Belum ada perangkat.'], 404);
        }

        return app(\App\Http\Controllers\Api\SensorController::class)
            ->command($request, $device->id);
    }
}
