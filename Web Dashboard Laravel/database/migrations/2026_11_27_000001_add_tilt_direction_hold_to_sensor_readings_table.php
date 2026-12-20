<?php

use Illuminate\Database\Migrations\Migration;
use Illuminate\Database\Schema\Blueprint;
use Illuminate\Support\Facades\Schema;

return new class extends Migration
{
    public function up(): void
    {
        Schema::table('sensor_readings', function (Blueprint $table) {
            $table->decimal('tilt', 7, 2)->nullable()->after('roll');        // sudut miring total dari tegak (derajat)
            $table->string('direction', 30)->nullable()->after('tilt');      // arah condong (depan, kanan, serong ...)
            $table->decimal('hold', 6, 1)->nullable()->after('direction');   // timer membungkuk (detik)
        });
    }

    public function down(): void
    {
        Schema::table('sensor_readings', function (Blueprint $table) {
            $table->dropColumn(['tilt', 'direction', 'hold']);
        });
    }
};
