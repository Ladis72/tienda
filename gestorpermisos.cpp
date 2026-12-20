#include "gestorpermisos.h"
#include "skip_sync_guard.h"

#include <QDebug>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>

GestorPermisos::GestorPermisos() : m_rolActivo(-1) {}

/**
 * @brief Carga los permisos del rol dado desde la tabla `permisos`.
 *
 * Borra los permisos previos del QSet y los reemplaza con los del nuevo rol.
 * Si el rol es negativo (sin sesión), el conjunto queda vacío → todo denegado.
 */
void GestorPermisos::cargarPermisos(int rol, const QString &conexion) {
  m_rolActivo = rol;
  m_permisos.clear();

  // Sin sesión = sin permisos
  if (rol < 0) {
    return;
  }

  QSqlDatabase db = QSqlDatabase::database(conexion);
  if (!db.isOpen()) {
    qDebug() << "GestorPermisos: conexión no abierta:" << conexion;
    return;
  }

  QSqlQuery query(db);
  query.prepare("SELECT clave FROM permisos WHERE rol = ?");
  query.bindValue(0, rol);
  if (query.exec()) {
    while (query.next()) {
      m_permisos.insert(query.value(0).toString());
    }
  } else {
    qDebug() << "GestorPermisos::cargarPermisos error:"
             << query.lastError().text();
  }

  qDebug() << "GestorPermisos: cargados" << m_permisos.size()
           << "permisos para rol" << rol;
}

/**
 * @brief Consulta si el rol activo tiene el permiso indicado.
 * @param clave Identificador como "ventas", "articulos.borrar", etc.
 */
bool GestorPermisos::tiene(const QString &clave) const {
  // El administrador (rol 0) siempre tiene acceso a todo de forma automática.
  if (m_rolActivo == 0) {
    return true;
  }
  return m_permisos.contains(clave);
}

/**
 * @brief Devuelve todas las claves de permiso distintas que existen en la BD.
 */
QStringList GestorPermisos::todasLasClaves(const QString &conexion) {
  QStringList claves;
  QSqlDatabase db = QSqlDatabase::database(conexion);
  if (!db.isOpen())
    return claves;

  QSqlQuery query(db);
  if (query.exec("SELECT DISTINCT clave FROM permisos ORDER BY clave")) {
    while (query.next()) {
      claves.append(query.value(0).toString());
    }
  }
  return claves;
}

/**
 * @brief Devuelve las claves concedidas a un rol específico.
 */
QStringList GestorPermisos::clavesDelRol(int rol, const QString &conexion) {
  QStringList claves;
  QSqlDatabase db = QSqlDatabase::database(conexion);
  if (!db.isOpen())
    return claves;

  QSqlQuery query(db);
  query.prepare("SELECT clave FROM permisos WHERE rol = ? ORDER BY clave");
  query.bindValue(0, rol);
  if (query.exec()) {
    while (query.next()) {
      claves.append(query.value(0).toString());
    }
  }
  return claves;
}

/**
 * @brief Concede un permiso a un rol. No produce error si ya existe.
 */
bool GestorPermisos::conceder(int rol, const QString &clave,
                              const QString &conexion) {
  QSqlDatabase db = QSqlDatabase::database(conexion);
  if (!db.isOpen())
    return false;

  QSqlQuery query(db);
  query.prepare("INSERT IGNORE INTO permisos (rol, clave) VALUES (?, ?)");
  query.bindValue(0, rol);
  query.bindValue(1, clave);
  if (!query.exec()) {
    qDebug() << "GestorPermisos::conceder error:" << query.lastError().text();
    return false;
  }
  return true;
}

/**
 * @brief Revoca un permiso de un rol.
 */
bool GestorPermisos::revocar(int rol, const QString &clave,
                             const QString &conexion) {
  QSqlDatabase db = QSqlDatabase::database(conexion);
  if (!db.isOpen())
    return false;

  QSqlQuery query(db);
  query.prepare("DELETE FROM permisos WHERE rol = ? AND clave = ?");
  query.bindValue(0, rol);
  query.bindValue(1, clave);
  if (!query.exec()) {
    qDebug() << "GestorPermisos::revocar error:" << query.lastError().text();
    return false;
  }
  return true;
}

/**
 * @brief Nombres descriptivos de los 5 roles del sistema.
 *
 * - 0: Administrador   → acceso total
 * - 1: Encargado       → gestión avanzada sin acceso a configuración del
 * sistema
 * - 2: Vendedor        → ventas, consultas básicas y gestión de stock
 * - 3: Cajero          → solo TPV y funciones mínimas de caja
 * - 4: Almacén         → gestión de stock, entradas, salidas y pedidos
 */
QStringList GestorPermisos::nombresRoles() {
  return {"Administrador", "Encargado", "Vendedor", "Cajero", "Almacén"};
}

/**
 * @brief Crea la tabla `permisos` si no existe y la rellena
 * con los permisos por defecto para los 5 roles.
 *
 * Utiliza IF NOT EXISTS y INSERT IGNORE para ser idempotente:
 * se puede llamar en cada arranque sin riesgo de duplicar datos.
 */
void GestorPermisos::inicializar(const QString &conexion) {
  QSqlDatabase db = QSqlDatabase::database(conexion);
  if (!db.isOpen()) {
    qDebug() << "GestorPermisos::inicializar: conexión no disponible";
    return;
  }

  QSqlQuery query(db);

  // Crear la tabla si no existe
  QString crearTabla = "CREATE TABLE IF NOT EXISTS permisos ("
                       "  id    INT AUTO_INCREMENT PRIMARY KEY,"
                       "  rol   INT NOT NULL,"
                       "  clave VARCHAR(64) NOT NULL,"
                       "  UNIQUE KEY uk_rol_clave (rol, clave)"
                       ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4";

  if (!query.exec(crearTabla)) {
    qDebug() << "GestorPermisos: error creando tabla permisos:"
             << query.lastError().text();
    return;
  }

  // Tabla de control para recordar qué permisos por defecto ya fueron sembrados
  // alguna vez y no volver a reinsertarlos si el administrador los revoca.
  const QString crearSembrados =
      "CREATE TABLE IF NOT EXISTS permisos_sembrados ("
      "  rol   INT NOT NULL,"
      "  clave VARCHAR(64) NOT NULL,"
      "  PRIMARY KEY (rol, clave)"
      ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4";
  if (!query.exec(crearSembrados)) {
    qDebug() << "GestorPermisos: error creando tabla permisos_sembrados:"
             << query.lastError().text();
    return;
  }

  // Insertar permisos por defecto solo para entradas nunca sembradas antes
  insertarPermisosPorDefecto(conexion);
  qDebug()
      << "GestorPermisos: permisos inicializados/actualizados correctamente";
}

/**
 * @brief Inserta los permisos por defecto de los 5 roles.
 *
 * Catálogo completo de permisos con notación granular:
 * - Claves simples: "ventas", "estadisticas", "tab_config" → acceso al módulo
 * - Claves granulares: "articulos.crear", "articulos.borrar" → acción
 * específica
 *
 * ROL 0 (Admin):      TODO
 * ROL 1 (Encargado):  Gestión avanzada, sin config sistema ni estadísticas
 * ROL 2 (Vendedor):   Ventas, consultas, stock básico
 * ROL 3 (Cajero):     Solo TPV y caja
 * ROL 4 (Almacén):    Stock, entradas, salidas, pedidos, etiquetas
 */
void GestorPermisos::insertarPermisosPorDefecto(const QString &conexion) {
  QSqlDatabase db = QSqlDatabase::database(conexion);
  if (!db.isOpen())
    return;

  // No encolar en sync_cola la inicialización por defecto de permisos en cada arranque
  SkipSyncGuard guard(conexion);

  // ── Catálogo completo de claves de permiso ──
  // Cada clave es una cadena identificadora de una funcionalidad o acción.
  //
  // Convención de nombres:
  //   "modulo"           → acceso general (abrir ventana / ver datos)
  //   "modulo.crear"     → crear nuevos registros
  //   "modulo.modificar" → editar registros existentes
  //   "modulo.borrar"    → eliminar registros

  // Estructura: {clave, {roles que la tienen}}
  struct PermisoDefault {
    const char *clave;
    QList<int> roles; // Roles a los que se concede
  };

  QList<PermisoDefault> catalogo = {
      // ── Ventas / TPV ──
      {"ventas", {0, 1, 2, 3}},
      {"promociones", {0}},

      // ── Artículos ──
      {"articulos", {0, 1, 2, 4}},
      {"articulos.crear", {0, 1}},
      {"articulos.modificar", {0, 1}},
      {"articulos.borrar", {0}},
      {"articulos.cambiar_codigo", {0, 1}},
      {"articulos.historial_precios", {0, 1, 2, 4}},
      {"articulos.trazabilidad", {0, 1, 4}},
      {"articulos.unificar", {0, 1}},
      {"articulos.coste", {0, 1}},            // Visualización de precios de coste/compra y márgenes
      {"articulos.catalogador_ia", {0, 1}},   // Enriquecimiento masivo con IA
      {"articulos.fotos_masivo", {0, 1}},     // Asignación y descarga masiva de fotos
      {"articulos.sync_imagenes", {0, 1}},    // Sincronización de imágenes entre equipos TPV

      // ── Familias ──
      {"familias", {0, 1}},
      {"familias.crear", {0, 1}},
      {"familias.modificar", {0, 1}},
      {"familias.borrar", {0}},
      {"familias.unificar", {0, 1}},

      // ── Fabricantes ──
      {"fabricantes", {0, 1}},
      {"fabricantes.crear", {0, 1}},
      {"fabricantes.modificar", {0, 1}},
      {"fabricantes.borrar", {0}},
      {"fabricantes.unificar", {0, 1}},

      // ── Clientes ──
      {"clientes", {0, 1, 2}},
      {"clientes.crear", {0, 1}},
      {"clientes.modificar", {0, 1}},
      {"clientes.borrar", {0}},
      {"clientes.unificar", {0, 1}},

      // ── Proveedores ──
      {"proveedores", {0, 1}},
      {"proveedores.crear", {0, 1}},
      {"proveedores.modificar", {0, 1}},
      {"proveedores.borrar", {0}},
      {"proveedores.unificar", {0, 1}},

      // ── Formas de pago ──
      {"formas_pago", {0, 1}},
      {"formas_pago.crear", {0}},
      {"formas_pago.modificar", {0}},
      {"formas_pago.borrar", {0}},

      // ── Usuarios ──
      {"usuarios", {0}},
      {"usuarios.crear", {0}},
      {"usuarios.modificar", {0}},
      {"usuarios.borrar", {0}},

      // ── Tiendas ──
      {"tiendas", {0}},

      // ── Formatos ──
      {"formatos", {0}},

      // ── Tipos entrada/salida ──
      {"tipos_entrada_salida", {0}},

      // ── Etiquetas ──
      {"etiquetas", {0, 1, 4}},

      // ── Entrada de mercancía ──
      {"entradas", {0, 1, 4}},
      {"entradas.crear", {0, 1, 4}},
      {"entradas.borrar", {0, 1}},
      {"entradas.aceptar_ambas", {0}},

      // ── Salidas ──
      {"salidas", {0, 1, 4}},
      {"salidas.crear", {0, 1, 4}},
      {"salidas.borrar", {0, 1}},
      {"salidas.aceptar_ambas", {0}},

      // ── Venta por artículo (listado) ──
      {"venta_articulos", {0, 1}},

      // ── Caducidades ──
      {"caducidades", {0, 1, 4}},

      // ── Caducados ──
      {"caducados", {0, 1, 4}},

      // ── Movimientos E/S ──
      {"movimientos", {0, 1, 4}},

      // ── Tickets ──
      {"tickets", {0, 1}},
      {"tickets.imprimir", {0, 1, 2, 3}},
      {"tickets.modificar", {0, 1}},
      {"tickets.facturar", {0, 1}},
      {"tickets.borrar", {0}},

      // ── Facturas ──
      {"facturas", {0, 1}},
      {"facturas.pagar", {0, 1}},
      {"facturas.editar", {0}},

      // ── Albaranes ──
      {"albaranes", {0, 1}},

      // ── Facturar albaranes ──
      {"facturar", {0, 1}},

      // ── Gestión de pedidos ──
      {"gestionar_pedidos", {0, 1, 4}},
      {"pedidos.crear", {0, 1, 4}},
      {"pedidos.modificar", {0, 1, 4}},
      {"pedidos.borrar", {0, 1}},
      {"pedidos.aceptar", {0, 1, 4}},
      {"pedidos.imprimir", {0, 1, 4}},

      // ── Cajas ──
      {"cajas", {0, 1, 3}},
      {"cajas.abrir", {0, 1, 3}},
      {"cajas.cerrar", {0, 1, 3}},
      {"cajas.retirar", {0, 1}},
      {"cajas.ver_arqueos", {0, 1}},          // Consulta de arqueos de caja y descuadres
      {"cajas.entradas_salidas", {0, 1, 3}},  // Movimientos de entradas/salidas de efectivo

      // ── Saneador / Alineación Global ──
      {"saneador_global", {0}},

      // ── Generar vales ──
      {"generar_vales", {0}},

      // ── Tienda Online (WooCommerce) ──
      // Solo Administradores (rol 0) por defecto
      {"tienda_online", {0}},

      // ── Actualizar clientes ──
      {"actualizar_clientes", {0}},

      // ── Listados ──
      {"listado_ventas", {0, 1}},
      {"listado_movimientos", {0}},
      {"listado_arqueos", {0}},
      {"listado_caducados", {0, 1, 4}},

      // ── Estadísticas e Inventario ──
      {"estadisticas", {0}},
      {"inventario", {0}},

      // ── Configuración ──
      {"config_ticket", {0}},
      {"configuracion", {0}},
      {"config_woocommerce", {0}},
      {"informes", {0}},
      {"impuestos", {0, 1}},
      {"copia_seguridad", {0, 1}},
      {"conectar", {0, 1}},
      {"config_base", {0}},
      {"config_local", {0}},
      {"tab_config", {0}},

      // ── Preparar (pedidos) ──
      {"preparar", {0, 1, 4}},

      // ── Notas y Avisos ──
      {"notas", {0, 1, 2, 3, 4}},
      {"notas.crear", {0, 1, 2, 3, 4}},
      {"notas.modificar", {0, 1, 2}},
      {"notas.borrar", {0, 1}},

      // ── Sistema de Encargos ──
      {"encargos", {0, 1, 2, 4}},
      {"encargos.crear", {0, 1, 2, 4}},
      {"encargos.modificar", {0, 1, 2, 4}},
      {"encargos.borrar", {0, 1}},
      {"encargos.cobrar", {0, 1, 2, 3}},
      {"encargos.imprimir", {0, 1, 2, 4}},

      // ── Visor de logs ──
      {"visor_log", {0}},
      {"visor_log.limpiar", {0}},

      // ── Asistente IA ──
      // Acceso general al chat; cada herramienta interna sigue filtrando por los permisos del rol
      {"asistente_ia", {0, 1, 2, 3, 4}},
      {"asistente_ia.conocimiento", {0, 1}},
      {"asistente_ia.logs", {0}},

      // ── Configuración Avanzada ──
      {"editor_permisos", {0}},
      {"verifactu", {0}},
      {"verificar_bd", {0}},

      // ── TPV (Acciones granulares) ──
      {"tpv.anadir", {0, 1, 2, 3}},
      {"tpv.borrar", {0, 1, 2}},
      {"tpv.borrar_todo", {0, 1}},
      {"tpv.cobrar", {0, 1, 2, 3}},
      {"tpv.preticket", {0, 1, 2, 3}},
      {"tpv.hacer_encargo", {0, 1, 2, 4}},
      {"tpv.gestor_encargos", {0, 1, 2, 4}},
  };

  // Migración puntual e idempotente para BD existentes: si aún no existe la
  // clave 'asistente_ia', esta es la primera ejecución tras esta revisión de
  // permisos, así que revocamos 'tienda_online' a roles no administradores sin
  // pisar cambios manuales futuros realizados desde EditorPermisos.
  QSqlQuery queryCheck(db);
  if (queryCheck.exec("SELECT COUNT(*) FROM permisos WHERE clave = 'asistente_ia'") &&
      queryCheck.next() && queryCheck.value(0).toInt() == 0) {
    QSqlQuery queryRevoke(db);
    if (!queryRevoke.exec("DELETE FROM permisos WHERE clave = 'tienda_online' AND rol <> 0")) {
      qDebug() << "GestorPermisos: error revocando tienda_online a roles no admin:"
               << queryRevoke.lastError().text();
    }
  }

  // Cargar entradas ya sembradas previamente para respetar revocaciones
  QSet<QString> yaSembrados;
  QSqlQuery qSem(db);
  if (qSem.exec("SELECT rol, clave FROM permisos_sembrados")) {
    while (qSem.next()) {
      yaSembrados.insert(
          QString("%1:%2").arg(qSem.value(0).toInt()).arg(qSem.value(1).toString()));
    }
  }

  // Si permisos_sembrados está vacía pero permisos ya tiene datos (BD existente),
  // registrar como ya sembradas las claves que ya existan en permisos para no
  // deshacer revocaciones históricas realizadas antes de esta mejora.
  QSet<QString> clavesExistentes;
  if (yaSembrados.isEmpty()) {
    QSqlQuery qExist(db);
    if (qExist.exec("SELECT DISTINCT clave FROM permisos")) {
      while (qExist.next()) {
        clavesExistentes.insert(qExist.value(0).toString());
      }
    }
  }

  QSqlQuery query(db);
  query.prepare("INSERT IGNORE INTO permisos (rol, clave) VALUES (?, ?)");
  QSqlQuery qMarcar(db);
  qMarcar.prepare("INSERT IGNORE INTO permisos_sembrados (rol, clave) VALUES (?, ?)");

  for (const auto &p : catalogo) {
    const QString claveStr(p.clave);
    const bool claveYaExistia = clavesExistentes.contains(claveStr);

    for (int rol : p.roles) {
      const QString par = QString("%1:%2").arg(rol).arg(claveStr);
      if (yaSembrados.contains(par)) {
        continue;
      }

      if (!claveYaExistia) {
        query.bindValue(0, rol);
        query.bindValue(1, claveStr);
        if (!query.exec()) {
          qDebug() << "GestorPermisos: error insertando" << claveStr << "para rol"
                   << rol << ":" << query.lastError().text();
          continue;
        }
      }

      qMarcar.bindValue(0, rol);
      qMarcar.bindValue(1, claveStr);
      if (!qMarcar.exec()) {
        qDebug() << "GestorPermisos: error marcando sembrado" << claveStr
                 << "para rol" << rol << ":" << qMarcar.lastError().text();
      }
    }
  }
}
