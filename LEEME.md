# Voz a MIDI: cómo compilarlo

1. Instala Git, CMake y un compilador:
   - Windows: Visual Studio Community con "Desarrollo para el escritorio con C++".
   - Mac: Xcode.
2. Abre una terminal en esta carpeta y ejecuta (necesita internet para descargar JUCE):

       cmake -B build
       cmake --build build --config Release

3. Busca la carpeta "Voz a MIDI.vst3" dentro de build/VozAMidi_artefacts y cópiala a:
   - Windows: C:\Program Files\Common Files\VST3
   - Mac: ~/Library/Audio/Plug-Ins/VST3
4. Pon el plugin en la pista de tu voz. En otra pista con un instrumento, elige como
   entrada MIDI la salida del plugin y graba. Los pasos exactos cambian según el programa.

La versión Standalone sirve para comprobar que abre; para grabar MIDI usa el VST3.
JUCE tiene sus propias condiciones de licencia: revísalas si vas a distribuir o vender el plugin.
