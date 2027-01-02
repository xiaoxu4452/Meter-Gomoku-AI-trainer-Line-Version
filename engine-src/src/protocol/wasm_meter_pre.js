// Emscripten pre-js glue: expose the sendCommand entry point expected by the
// web worker and defer protocol-session creation until the runtime (including
// the pre-warmed pthread pool) is fully initialised.
Module['_meterPending'] = [];
Module['sendCommand'] = function (line) {
  Module['_meterPending'].push(String(line));
  if (!Module['_meterReady']) return;
  Module['_meterDrainPending']();
};
Module['_meterDrainPending'] = function () {
  if (!Module['_meterReady'] || Module['_meterDraining']) return;
  if (!Module['_meterSendCmd'] && typeof Module['cwrap'] === 'function') {
    Module['_meterSendCmd'] = Module['cwrap']('meter_command', null, ['string']);
  }
  if (!Module['_meterSendCmd']) return;
  Module['_meterDraining'] = true;
  try {
    while (Module['_meterPending'].length) {
      Module['_meterSendCmd'](Module['_meterPending'].shift());
    }
  } finally {
    Module['_meterDraining'] = false;
  }
};
Module['_meterBoot'] = function () {
  if (Module['_meterReady']) return;
  if (typeof Module['_meter_init'] !== 'function') {
    setTimeout(Module['_meterBoot'], 0);
    return;
  }
  Module['_meter_init']();
  Module['_meterReady'] = true;
  Module['_meterDrainPending']();
};
Module['preRun'] = Module['preRun'] || [];
Module['preRun'].push(function () {
  var prev = Module['onRuntimeInitialized'];
  Module['onRuntimeInitialized'] = function () {
    if (typeof prev === 'function') prev();
    setTimeout(Module['_meterBoot'], 0);
  };
});
