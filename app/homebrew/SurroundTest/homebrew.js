/* Surround Test - entrada para el Homebrew Launcher de websrv.
 *
 * Mismo formato que homebrew/Wolf4SDL/homebrew.js de ps5-payload-dev/websrv:
 * main() devuelve el objeto que se muestra, y onclick devuelve
 * {path, cwd, env, args} para que websrv lance el ELF con /hbldr (dentro de
 * una app real, con el usuario en primer plano).
 * Si existen homebrew.js y eboot.elf, websrv usa homebrew.js
 * (assets/localStore.js, HOMEBREW_AUTO_SCAN_ALLOWED_EXEC_NAMES).
 */

async function main() {
    const CWD = window.workingDir;

    return {
        mainText: "Surround Test",
        secondaryText: "Música y prueba de parlantes 5.1 / 7.1",
        onclick: async () => {
            return {
                path: CWD + '/surround-test.elf',
                cwd: CWD,
                env: {HOME: CWD},
                args: []
            };
        }
    };
}
