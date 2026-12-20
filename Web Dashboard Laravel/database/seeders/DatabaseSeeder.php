<?php

namespace Database\Seeders;

use App\Models\Device;
use App\Models\User;
use Illuminate\Database\Seeder;

class DatabaseSeeder extends Seeder
{
    public function run(): void
    {
        // Akun untuk login dashboard
        $user = User::firstOrCreate(
            ['email' => 'test@example.com'],
            ['name' => 'Test User', 'password' => 'password']
        );

        // Perangkat harus terdaftar; device_id harus sama dengan DEVICE_ID di unit_depan_final.ino
        Device::firstOrCreate(
            ['device_id' => 'belt-01'],
            [
                'user_id' => $user->id,
                'name' => 'Sabuk Postur 01',
                'angle_threshold' => 20,
                'duration_threshold' => 10,
            ]
        );
    }
}
