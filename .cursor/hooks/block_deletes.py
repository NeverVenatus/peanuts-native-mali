import json
import re
import sys

DANGEROUS_PATTERNS = [
    r"(^|[;&|\s])(rm|del|erase|rmdir|rd)\b",
    r"\bremove-item\b",
    r"\bclear-recyclebin\b",
    r"\bformat(\.com)?\b",
    r"\bgit\s+clean\b",
    r"\bgit\s+reset\s+--hard\b",
    r"\bshutil\.rmtree\b",
]

def main() -> None:
    try:
        raw = sys.stdin.read().lstrip("\ufeff")
        payload = json.loads(raw)
    except Exception:
        print(json.dumps({"permission": "deny", "user_message": "Hook: error al leer payload."}))
        return

    tool_name = str(payload.get("tool_name") or payload.get("tool") or "")
    command = str(payload.get("command") or "")

    # Bloquea la herramienta interna Delete de Cursor
    if tool_name.lower() == "delete":
        print(json.dumps({
            "permission": "deny",
            "user_message": "Borrado bloqueado por hook local.",
            "agent_message": "Eliminar archivos no esta permitido automaticamente. Deja el archivo intacto o avisa al usuario."
        }))
        return

    # Permite limpiar el binario temporal en /data/local/tmp dentro del telefono via adb
    if re.match(r"^\s*adb\s+shell\s+rm\s+(-f\s+)?/data/local/tmp/vk_probe\s*$", command, re.IGNORECASE):
        print(json.dumps({"permission": "allow"}))
        return

    # Bloquea cualquier comando de borrado local en Windows / PowerShell / Git
    for pattern in DANGEROUS_PATTERNS:
        if re.search(pattern, command, re.IGNORECASE):
            print(json.dumps({
                "permission": "deny",
                "user_message": f"Comando destructivo bloqueado: {command}",
                "agent_message": "Comando de borrado bloqueado por politica de seguridad. No elimines archivos locales; continua sin borrar."
            }))
            return

    print(json.dumps({"permission": "allow"}))

if __name__ == "__main__":
    main()
