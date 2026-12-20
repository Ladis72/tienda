#include "motorpromociones.h"
#include "configuracion.h"

#include <QDate>
#include <QDebug>
#include <QMap>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <algorithm>
#include <cmath>
#include <limits>

extern Configuracion *conf;

namespace {

/// Redondeo estándar a N decimales evitando "-0.00".
double redondear(double valor, int decimales = 2) {
  if (qFuzzyIsNull(valor)) {
    return 0.0;
  }
  const double factor = std::pow(10.0, qMax(0, decimales));
  const double r = std::round(valor * factor) / factor;
  return qFuzzyIsNull(r) ? 0.0 : r;
}

/// Representación en memoria de una línea base de `lineasticket_tmp`.
struct LineaBase {
  int id = 0;
  QString cod;
  QString descripcion;
  int cantidad = 0;
  double iva = 0.0;
  double precio = 0.0;
  double descuento = 0.0;
  double totalLinea = 0.0;
  double precioOrig = 0.0;
  double descuentoOrig = 0.0;
  double totalLineaOrig = 0.0;
};

/// Artículo asociado a una promoción (disparador o regalo).
struct ArticuloRegla {
  QString cod;
  double cantidad = 1.0;
  double descuentoRegalo = 100.0;
};

/// Promoción cargada desde BD lista para evaluación.
struct PromoRegla {
  QString uuid;
  QString nombre;
  QString tipo;
  bool acumulable = false;
  int prioridad = 10;
  double cantidadMinima = 1.0;
  int cantidadLleva = 0;
  int cantidadPaga = 0;
  int unidadDescuento = 2;
  double descuentoPct = 0.0;
  double descuentoImp = 0.0;
  double precioFijo = 0.0;
  bool soloFidelidad = false;
  int limiteUnidades = 0; ///< 0 = sin límite global
  int unidadesUsadas = 0; ///< Usos/unidades ya consumidos entre tiendas
  QList<ArticuloRegla> disparadores;
  QList<ArticuloRegla> regalos;
};

/// Inserta o actualiza el registro de estado original de una línea modificada.
void registrarLineaModificada(QSqlDatabase &db, int ordenTicket,
                              const LineaBase &linea, const QString &promoUuid,
                              QSet<int> &yaGuardadasOrig,
                              int unidadesConsumidas = 0) {
  if (yaGuardadasOrig.contains(linea.id)) {
    return;
  }
  QSqlQuery q(db);
  q.prepare("INSERT INTO tpv_lineas_promo "
            "(id_linea_tmp, orden, tipo_registro, promo_uuid, "
            " precio_orig, descuento_orig, totallinea_orig, "
            " unidades_consumidas) "
            "VALUES (?, ?, 'MODIFICADA', ?, ?, ?, ?, ?) "
            "ON DUPLICATE KEY UPDATE promo_uuid = VALUES(promo_uuid), "
            "unidades_consumidas = GREATEST(unidades_consumidas, VALUES(unidades_consumidas))");
  q.addBindValue(linea.id);
  q.addBindValue(ordenTicket);
  q.addBindValue(promoUuid);
  q.addBindValue(linea.precioOrig);
  q.addBindValue(linea.descuentoOrig);
  q.addBindValue(linea.totalLineaOrig);
  q.addBindValue(unidadesConsumidas);
  if (!q.exec()) {
    qWarning() << "MotorPromociones: error guardando línea modificada:"
               << q.lastError().text();
    return;
  }
  yaGuardadasOrig.insert(linea.id);
}

/// Actualiza unidades_consumidas en la primera entrada registrada para una promo del ticket.
void registrarConsumoPromo(QSqlDatabase &db, int ordenTicket,
                           const QString &promoUuid, int unidadesConsumidas) {
  if (unidadesConsumidas <= 0) {
    return;
  }
  QSqlQuery q(db);
  q.prepare("UPDATE tpv_lineas_promo "
            "SET unidades_consumidas = ? "
            "WHERE orden = ? AND promo_uuid = ? "
            "LIMIT 1");
  q.addBindValue(unidadesConsumidas);
  q.addBindValue(ordenTicket);
  q.addBindValue(promoUuid);
  if (!q.exec()) {
    qWarning() << "MotorPromociones: error guardando unidades_consumidas:"
               << q.lastError().text();
  }
}

/// Actualiza precio, descuento y totallinea de una línea en lineasticket_tmp.
bool actualizarLineaTmp(QSqlDatabase &db, const LineaBase &linea) {
  QSqlQuery q(db);
  q.prepare("UPDATE lineasticket_tmp "
            "SET precio = ?, descuento = ?, totallinea = ? "
            "WHERE id = ?");
  q.addBindValue(linea.precio);
  q.addBindValue(linea.descuento);
  q.addBindValue(linea.totalLinea);
  q.addBindValue(linea.id);
  if (!q.exec()) {
    qWarning() << "MotorPromociones: error actualizando lineasticket_tmp:"
               << q.lastError().text();
    return false;
  }
  return true;
}

/// Inserta una línea automática (DTO_AUTO o REGALO_AUTO) en lineasticket_tmp y la registra.
bool insertarLineaAuto(QSqlDatabase &db, int ordenTicket, const QString &cod,
                       const QString &descripcion, int cantidad, double iva,
                       double precio, double descuento, double totalLinea,
                       const QString &tipoRegistro, const QString &promoUuid) {
  QSqlQuery q(db);
  q.prepare("INSERT INTO lineasticket_tmp "
            "VALUES (NULL, ?, ?, ?, ?, ?, ?, ?, ?)");
  q.addBindValue(ordenTicket);
  // Respetar límites reales de las columnas cod (CHAR(13)) y descripcion (CHAR(50))
  q.addBindValue(cod.trimmed().left(13));
  q.addBindValue(descripcion.trimmed().left(50));
  q.addBindValue(cantidad);
  q.addBindValue(iva);
  q.addBindValue(precio);
  q.addBindValue(descuento);
  q.addBindValue(totalLinea);
  if (!q.exec()) {
    qWarning() << "MotorPromociones: error insertando línea automática:"
               << q.lastError().text();
    return false;
  }

  const int idNueva = q.lastInsertId().toInt();
  if (idNueva <= 0) {
    return false;
  }

  QSqlQuery qReg(db);
  qReg.prepare("INSERT INTO tpv_lineas_promo "
               "(id_linea_tmp, orden, tipo_registro, promo_uuid, "
               " unidades_consumidas) "
               "VALUES (?, ?, ?, ?, 0)");
  qReg.addBindValue(idNueva);
  qReg.addBindValue(ordenTicket);
  qReg.addBindValue(tipoRegistro);
  qReg.addBindValue(promoUuid);
  if (!qReg.exec()) {
    qWarning() << "MotorPromociones: error registrando línea automática:"
               << qReg.lastError().text();
    return false;
  }
  return true;
}

} // namespace

// ─────────────────────────────────────────────────────────────────────────────
// Utilidades de Packs
// ─────────────────────────────────────────────────────────────────────────────

bool MotorPromociones::esArticuloPack(const QString &conexion,
                                      const QString &codArticulo) {
  const QString cod = codArticulo.trimmed();
  if (cod.isEmpty()) {
    return false;
  }
  QSqlDatabase db = QSqlDatabase::database(conexion);
  if (!db.isOpen()) {
    return false;
  }
  QSqlQuery q(db);
  q.prepare("SELECT COALESCE(es_pack, 0) FROM articulos WHERE cod = ?");
  q.addBindValue(cod);
  return q.exec() && q.next() && q.value(0).toBool();
}

QList<MotorPromociones::ComponentePack>
MotorPromociones::obtenerComponentesPack(const QString &conexion,
                                         const QString &codPack) {
  QList<ComponentePack> resultado;
  const QString cod = codPack.trimmed();
  if (cod.isEmpty()) {
    return resultado;
  }
  QSqlDatabase db = QSqlDatabase::database(conexion);
  if (!db.isOpen()) {
    return resultado;
  }
  QSqlQuery q(db);
  q.prepare(
      "SELECT pk.cod_componente, COALESCE(a.descripcion, ''), pk.cantidad, "
      "COALESCE((SELECT SUM(l.cantidad) FROM lotes l WHERE l.ean = pk.cod_componente), 0) "
      "FROM articulo_packs pk "
      "LEFT JOIN articulos a ON a.cod = pk.cod_componente "
      "WHERE pk.cod_pack = ? "
      "ORDER BY pk.orden ASC, pk.cod_componente ASC");
  q.addBindValue(cod);
  if (!q.exec()) {
    qWarning() << "MotorPromociones::obtenerComponentesPack error:"
               << q.lastError().text();
    return resultado;
  }
  while (q.next()) {
    ComponentePack c;
    c.codComponente = q.value(0).toString();
    c.descripcion = q.value(1).toString();
    c.cantidad = q.value(2).toDouble();
    c.stockActual = q.value(3).toDouble();
    resultado.append(c);
  }
  return resultado;
}

int MotorPromociones::calcularStockDisponiblePack(const QString &conexion,
                                                  const QString &codPack) {
  if (!esArticuloPack(conexion, codPack)) {
    return -1;
  }
  const QList<ComponentePack> comps = obtenerComponentesPack(conexion, codPack);
  if (comps.isEmpty()) {
    return -1;
  }

  double minPacks = std::numeric_limits<double>::max();
  for (const auto &c : comps) {
    if (c.cantidad <= 0.0) {
      continue;
    }
    const double packsPosibles = std::floor(c.stockActual / c.cantidad);
    if (packsPosibles < minPacks) {
      minPacks = packsPosibles;
    }
  }
  if (minPacks == std::numeric_limits<double>::max()) {
    return -1;
  }
  return static_cast<int>(minPacks);
}

// ─────────────────────────────────────────────────────────────────────────────
// Metadatos locales de promociones en TPV
// ─────────────────────────────────────────────────────────────────────────────

bool MotorPromociones::esLineaAutoPromo(const QString &conexion,
                                        int idLineaTmp) {
  if (idLineaTmp <= 0) {
    return false;
  }
  QSqlDatabase db = QSqlDatabase::database(conexion);
  if (!db.isOpen()) {
    return false;
  }
  QSqlQuery q(db);
  q.prepare("SELECT 1 FROM tpv_lineas_promo "
            "WHERE id_linea_tmp = ? "
            "AND tipo_registro IN ('REGALO_AUTO', 'DTO_AUTO') "
            "LIMIT 1");
  q.addBindValue(idLineaTmp);
  return q.exec() && q.next();
}

void MotorPromociones::limpiarRegistrosTicket(const QString &conexion,
                                              int ordenTicket) {
  if (ordenTicket <= 0) {
    return;
  }
  QSqlDatabase db = QSqlDatabase::database(conexion);
  if (!db.isOpen()) {
    return;
  }
  QSqlQuery q(db);
  q.prepare("DELETE FROM tpv_lineas_promo WHERE orden = ?");
  q.addBindValue(ordenTicket);
  q.exec();
}

void MotorPromociones::eliminarRegistroLinea(const QString &conexion,
                                             int idLineaTmp) {
  if (idLineaTmp <= 0) {
    return;
  }
  QSqlDatabase db = QSqlDatabase::database(conexion);
  if (!db.isOpen()) {
    return;
  }
  QSqlQuery q(db);
  q.prepare("DELETE FROM tpv_lineas_promo WHERE id_linea_tmp = ?");
  q.addBindValue(idLineaTmp);
  q.exec();
}

// ─────────────────────────────────────────────────────────────────────────────
// Motor idempotente de recálculo de ticket
// ─────────────────────────────────────────────────────────────────────────────

QStringList MotorPromociones::recalcularTicket(const QString &conexion,
                                               int ordenTicket, int idCliente) {
  QStringList aplicadas;
  if (ordenTicket <= 0) {
    return aplicadas;
  }

  QSqlDatabase db = QSqlDatabase::database(conexion);
  if (!db.isOpen()) {
    return aplicadas;
  }

  // ── Paso A: Restaurar estado base del ticket temporal ────────────────────
  // 1) Eliminar líneas automáticas previas (regalos y descuentos)
  QSqlQuery qDelAuto(db);
  qDelAuto.prepare(
      "DELETE lt FROM lineasticket_tmp lt "
      "INNER JOIN tpv_lineas_promo tlp ON tlp.id_linea_tmp = lt.id "
      "WHERE tlp.orden = ? "
      "AND tlp.tipo_registro IN ('REGALO_AUTO', 'DTO_AUTO')");
  qDelAuto.addBindValue(ordenTicket);
  if (!qDelAuto.exec()) {
    qWarning() << "MotorPromociones: error borrando líneas auto:"
               << qDelAuto.lastError().text();
    return aplicadas;
  }

  // 2) Restaurar precios y descuentos originales de líneas modificadas
  QSqlQuery qRest(db);
  qRest.prepare(
      "UPDATE lineasticket_tmp lt "
      "INNER JOIN tpv_lineas_promo tlp ON tlp.id_linea_tmp = lt.id "
      "SET lt.precio = tlp.precio_orig, "
      "    lt.descuento = tlp.descuento_orig, "
      "    lt.totallinea = tlp.totallinea_orig "
      "WHERE tlp.orden = ? AND tlp.tipo_registro = 'MODIFICADA'");
  qRest.addBindValue(ordenTicket);
  if (!qRest.exec()) {
    qWarning() << "MotorPromociones: error restaurando líneas originales:"
               << qRest.lastError().text();
    return aplicadas;
  }

  // 3) Limpiar los registros previos de este ticket en tpv_lineas_promo
  limpiarRegistrosTicket(conexion, ordenTicket);

  // ── Paso B: Leer líneas base elegibles ───────────────────────────────────
  QList<LineaBase> lineas;
  QSqlQuery qLin(db);
  qLin.prepare("SELECT id, cod, descripcion, cantidad, iva, precio, descuento, "
               "totallinea FROM lineasticket_tmp "
               "WHERE orden = ? ORDER BY id ASC");
  qLin.addBindValue(ordenTicket);
  if (!qLin.exec()) {
    return aplicadas;
  }
  while (qLin.next()) {
    const QString cod = qLin.value(1).toString().trimmed();
    const int cant = qLin.value(3).toInt();
    // Ignorar códigos ficticios (envíos/comisiones/vales) y devoluciones
    if (cod.isEmpty() || cod == QLatin1String("0") ||
        cod == QLatin1String("9999999999999") || cant <= 0) {
      continue;
    }
    LineaBase lb;
    lb.id = qLin.value(0).toInt();
    lb.cod = cod;
    lb.descripcion = qLin.value(2).toString();
    lb.cantidad = cant;
    lb.iva = qLin.value(4).toDouble();
    lb.precio = qLin.value(5).toDouble();
    lb.descuento = qLin.value(6).toDouble();
    lb.totalLinea = qLin.value(7).toDouble();
    lb.precioOrig = lb.precio;
    lb.descuentoOrig = lb.descuento;
    lb.totalLineaOrig = lb.totalLinea;
    lineas.append(lb);
  }
  if (lineas.isEmpty()) {
    return aplicadas;
  }

  // ── Paso C: Cargar promociones vigentes hoy en la tienda local ───────────
  int idTiendaLocal = 0;
  QSqlQuery qTienda(db);
  if (qTienda.exec("SELECT id FROM tiendas WHERE local = 1 LIMIT 1") &&
      qTienda.next()) {
    idTiendaLocal = qTienda.value(0).toInt();
  }

  const QString hoy = QDate::currentDate().toString("yyyy-MM-dd");
  QList<PromoRegla> promos;
  QSqlQuery qPromos(db);
  qPromos.prepare(
      "SELECT p.uuid, p.nombre, p.tipo, p.acumulable, p.prioridad, "
      "p.cantidad_minima, p.cantidad_lleva, p.cantidad_paga, "
      "p.unidad_descuento, p.descuento_porcentaje, p.descuento_importe, "
      "p.precio_fijo, p.solo_clientes_fidelidad, "
      "p.limite_unidades, p.unidades_usadas "
      "FROM promociones p "
      "WHERE p.activa = 1 "
      "AND (p.limite_unidades = 0 OR p.unidades_usadas < p.limite_unidades) "
      "AND (p.fecha_inicio IS NULL OR p.fecha_inicio <= ?) "
      "AND (p.fecha_fin IS NULL OR p.fecha_fin >= ?) "
      "AND (p.todas_tiendas = 1 OR EXISTS ("
      "  SELECT 1 FROM promocion_tiendas pt "
      "  WHERE pt.promo_uuid = p.uuid AND pt.id_tienda = ? "
      "  AND pt.disponible = 1"
      ")) "
      "ORDER BY p.prioridad ASC, p.nombre ASC");
  qPromos.addBindValue(hoy);
  qPromos.addBindValue(hoy);
  qPromos.addBindValue(idTiendaLocal);
  if (!qPromos.exec()) {
    qWarning() << "MotorPromociones: error consultando promociones:"
               << qPromos.lastError().text();
    return aplicadas;
  }

  while (qPromos.next()) {
    PromoRegla pr;
    pr.uuid = qPromos.value(0).toString();
    pr.nombre = qPromos.value(1).toString();
    pr.tipo = qPromos.value(2).toString();
    pr.acumulable = qPromos.value(3).toBool();
    pr.prioridad = qPromos.value(4).toInt();
    pr.cantidadMinima = qPromos.value(5).toDouble();
    pr.cantidadLleva = qPromos.value(6).toInt();
    pr.cantidadPaga = qPromos.value(7).toInt();
    pr.unidadDescuento = qMax(2, qPromos.value(8).toInt());
    pr.descuentoPct = qPromos.value(9).toDouble();
    pr.descuentoImp = qPromos.value(10).toDouble();
    pr.precioFijo = qPromos.value(11).toDouble();
    pr.soloFidelidad = qPromos.value(12).toBool();
    pr.limiteUnidades = qPromos.value(13).toInt();
    pr.unidadesUsadas = qPromos.value(14).toInt();

    // Si es exclusiva para clientes de fidelidad, ignorar cliente contado (<= 1)
    if (pr.soloFidelidad && idCliente <= 1) {
      continue;
    }
    promos.append(pr);
  }
  if (promos.isEmpty()) {
    return aplicadas;
  }

  // Cargar los artículos (disparadores y regalos) de las promociones activas
  for (auto &pr : promos) {
    QSqlQuery qArt(db);
    qArt.prepare("SELECT cod_articulo, rol, cantidad, descuento_regalo "
                 "FROM promocion_articulos WHERE promo_uuid = ?");
    qArt.addBindValue(pr.uuid);
    if (!qArt.exec()) {
      continue;
    }
    while (qArt.next()) {
      ArticuloRegla ar;
      ar.cod = qArt.value(0).toString().trimmed();
      ar.cantidad = qArt.value(2).toDouble();
      ar.descuentoRegalo = qArt.value(3).toDouble();
      if (qArt.value(1).toString() == QLatin1String("REGALO")) {
        pr.regalos.append(ar);
      } else {
        pr.disparadores.append(ar);
      }
    }
  }

  // ── Paso D: Evaluar cada promoción según prioridad y acumulabilidad ──────
  QSet<int> lineasBloqueadas;
  QSet<int> lineasYaGuardadasOrig;

  // Helper para insertar líneas DTO_AUTO desglosadas por tramo de IVA
  auto insertarDescuentoPorIva = [&](const QMap<double, double> &ahorroPorIva,
                                     const QString &prefijoDesc,
                                     const PromoRegla &pr) -> bool {
    bool inserto = false;
    for (auto it = ahorroPorIva.constBegin(); it != ahorroPorIva.constEnd();
         ++it) {
      const double ahorro = redondear(it.value(), 2);
      if (ahorro <= 0.0) {
        continue;
      }
      if (insertarLineaAuto(db, ordenTicket, QStringLiteral("0"),
                            (prefijoDesc + pr.nombre).left(50), 1, it.key(),
                            -ahorro, 0.0, -ahorro,
                            QStringLiteral("DTO_AUTO"), pr.uuid)) {
        inserto = true;
      }
    }
    return inserto;
  };

  for (const auto &pr : std::as_const(promos)) {
    if (pr.disparadores.isEmpty()) {
      continue;
    }

    QSet<QString> setDisparadores;
    for (const auto &ar : pr.disparadores) {
      setDisparadores.insert(ar.cod);
    }

    // Recoger índices de líneas elegibles (no bloqueadas por una promo previa no acumulable)
    QList<int> idxsElegibles;
    int totalUdsElegibles = 0;
    for (int i = 0; i < lineas.size(); ++i) {
      if (lineasBloqueadas.contains(lineas[i].id)) {
        continue;
      }
      if (setDisparadores.contains(lineas[i].cod)) {
        idxsElegibles.append(i);
        totalUdsElegibles += lineas[i].cantidad;
      }
    }
    if (idxsElegibles.isEmpty() || totalUdsElegibles <= 0) {
      continue;
    }

    bool promoAplicada = false;
    int unidadesConsumidas = 0;
    const bool tieneLimite = (pr.limiteUnidades > 0);
    int restantes =
        tieneLimite ? qMax(0, pr.limiteUnidades - pr.unidadesUsadas)
                    : std::numeric_limits<int>::max();
    if (tieneLimite && restantes <= 0) {
      continue;
    }

    // ── DESCUENTO_PORCENTAJE / ESCALADO_CANTIDAD (modo %) ──────────────────
    const bool esPorcentaje =
        (pr.tipo == QLatin1String("DESCUENTO_PORCENTAJE")) ||
        (pr.tipo == QLatin1String("ESCALADO_CANTIDAD") &&
         pr.precioFijo <= 0.0 && pr.descuentoPct > 0.0);

    // ── PRECIO_FIJO / ESCALADO_CANTIDAD (modo precio fijo) ─────────────────
    const bool esPrecioFijo =
        (pr.tipo == QLatin1String("PRECIO_FIJO")) ||
        (pr.tipo == QLatin1String("ESCALADO_CANTIDAD") && pr.precioFijo > 0.0);

    if (esPorcentaje) {
      if (totalUdsElegibles >= pr.cantidadMinima && pr.descuentoPct > 0.0) {
        for (int idx : idxsElegibles) {
          if (restantes <= 0) {
            break;
          }
          LineaBase &lb = lineas[idx];
          double nuevoDto = pr.descuentoPct;
          if (lb.descuento > 0.0 && pr.acumulable) {
            // Componer descuentos sucesivos cuando es acumulable
            nuevoDto =
                100.0 - ((100.0 - lb.descuento) * (100.0 - pr.descuentoPct) /
                         100.0);
          } else {
            nuevoDto = qMax(lb.descuento, pr.descuentoPct);
          }
          nuevoDto = redondear(qBound(0.0, nuevoDto, 100.0), 2);
          const double nuevoTotal =
              redondear(lb.precio * lb.cantidad * (1.0 - nuevoDto / 100.0), 2);
          if (nuevoTotal < lb.totalLinea - 0.0001 ||
              nuevoDto > lb.descuento + 0.0001) {
            if (!tieneLimite || lb.cantidad <= restantes) {
              registrarLineaModificada(db, ordenTicket, lb, pr.uuid,
                                       lineasYaGuardadasOrig);
              lb.descuento = nuevoDto;
              lb.totalLinea = nuevoTotal;
              if (actualizarLineaTmp(db, lb)) {
                promoAplicada = true;
                unidadesConsumidas += lb.cantidad;
                if (tieneLimite) {
                  restantes -= lb.cantidad;
                }
              }
            } else {
              // Cupo parcial en la línea: descontar solo las unidades restantes vía DTO_AUTO
              const double pUdEf = lb.totalLinea / lb.cantidad;
              const double ahorro =
                  redondear(pUdEf * restantes * (pr.descuentoPct / 100.0), 2);
              if (ahorro > 0.0 &&
                  insertarLineaAuto(
                      db, ordenTicket, QStringLiteral("0"),
                      (QStringLiteral("PROMO: ") + pr.nombre).left(50), 1,
                      lb.iva, -ahorro, 0.0, -ahorro,
                      QStringLiteral("DTO_AUTO"), pr.uuid)) {
                promoAplicada = true;
                unidadesConsumidas += restantes;
                restantes = 0;
              }
            }
          }
        }
      }
    } else if (esPrecioFijo) {
      if (totalUdsElegibles >= pr.cantidadMinima && pr.precioFijo > 0.0) {
        for (int idx : idxsElegibles) {
          if (restantes <= 0) {
            break;
          }
          LineaBase &lb = lineas[idx];
          const double totalConFijo =
              redondear(pr.precioFijo * lb.cantidad, 2);
          if (pr.precioFijo < lb.precio - 0.0001 ||
              totalConFijo < lb.totalLinea - 0.0001) {
            if (!tieneLimite || lb.cantidad <= restantes) {
              registrarLineaModificada(db, ordenTicket, lb, pr.uuid,
                                       lineasYaGuardadasOrig);
              lb.precio = redondear(pr.precioFijo, 3);
              lb.descuento = 0.0;
              lb.totalLinea = totalConFijo;
              if (actualizarLineaTmp(db, lb)) {
                promoAplicada = true;
                unidadesConsumidas += lb.cantidad;
                if (tieneLimite) {
                  restantes -= lb.cantidad;
                }
              }
            } else {
              // Cupo parcial en la línea: ajustar la diferencia solo para las unidades restantes
              const double pUdEf = lb.totalLinea / lb.cantidad;
              const double ahorro =
                  redondear(qMax(0.0, pUdEf - pr.precioFijo) * restantes, 2);
              if (ahorro > 0.0 &&
                  insertarLineaAuto(
                      db, ordenTicket, QStringLiteral("0"),
                      (QStringLiteral("PROMO: ") + pr.nombre).left(50), 1,
                      lb.iva, -ahorro, 0.0, -ahorro,
                      QStringLiteral("DTO_AUTO"), pr.uuid)) {
                promoAplicada = true;
                unidadesConsumidas += restantes;
                restantes = 0;
              }
            }
          }
        }
      }
    } else if (pr.tipo == QLatin1String("DESCUENTO_IMPORTE")) {
      if (totalUdsElegibles >= pr.cantidadMinima && pr.descuentoImp > 0.0) {
        QMap<double, double> ahorroPorIva;
        for (int idx : idxsElegibles) {
          if (restantes <= 0) {
            break;
          }
          const LineaBase &lb = lineas[idx];
          const int udsAplicar =
              tieneLimite ? qMin(lb.cantidad, restantes) : lb.cantidad;
          if (udsAplicar <= 0) {
            continue;
          }
          const double maxLinea = (lb.totalLinea / lb.cantidad) * udsAplicar;
          const double ahorro = qMin(maxLinea, pr.descuentoImp * udsAplicar);
          if (ahorro > 0.0) {
            ahorroPorIva[lb.iva] += ahorro;
            unidadesConsumidas += udsAplicar;
            if (tieneLimite) {
              restantes -= udsAplicar;
            }
          }
        }
        promoAplicada = insertarDescuentoPorIva(
            ahorroPorIva, QStringLiteral("PROMO: "), pr);
      }
    } else if (pr.tipo == QLatin1String("NXM")) {
      if (pr.cantidadLleva > pr.cantidadPaga && pr.cantidadPaga >= 1) {
        int grupos = totalUdsElegibles / pr.cantidadLleva;
        if (tieneLimite) {
          grupos = qMin(grupos, restantes);
        }
        const int udsGratis = grupos * (pr.cantidadLleva - pr.cantidadPaga);
        if (udsGratis > 0) {
          // Desglosar por unidad para bonificar siempre las unidades más baratas
          struct UdPrecio {
            double precioEfectivo;
            double iva;
          };
          QList<UdPrecio> unidades;
          for (int idx : idxsElegibles) {
            const LineaBase &lb = lineas[idx];
            const double pEf = lb.totalLinea / lb.cantidad;
            for (int u = 0; u < lb.cantidad; ++u) {
              unidades.append({pEf, lb.iva});
            }
          }
          std::sort(unidades.begin(), unidades.end(),
                    [](const UdPrecio &a, const UdPrecio &b) {
                      return a.precioEfectivo < b.precioEfectivo;
                    });
          QMap<double, double> ahorroPorIva;
          for (int i = 0; i < udsGratis && i < unidades.size(); ++i) {
            ahorroPorIva[unidades[i].iva] += unidades[i].precioEfectivo;
          }
          const QString pref = QString("PROMO %1x%2: ")
                                   .arg(pr.cantidadLleva)
                                   .arg(pr.cantidadPaga);
          promoAplicada = insertarDescuentoPorIva(ahorroPorIva, pref, pr);
          if (promoAplicada) {
            unidadesConsumidas = grupos;
          }
        }
      }
    } else if (pr.tipo == QLatin1String("SEGUNDA_UNIDAD")) {
      if (pr.unidadDescuento >= 2 && pr.descuentoPct > 0.0) {
        int udsConDto = totalUdsElegibles / pr.unidadDescuento;
        if (tieneLimite) {
          udsConDto = qMin(udsConDto, restantes);
        }
        if (udsConDto > 0) {
          struct UdPrecio {
            double precioEfectivo;
            double iva;
          };
          QList<UdPrecio> unidades;
          for (int idx : idxsElegibles) {
            const LineaBase &lb = lineas[idx];
            const double pEf = lb.totalLinea / lb.cantidad;
            for (int u = 0; u < lb.cantidad; ++u) {
              unidades.append({pEf, lb.iva});
            }
          }
          std::sort(unidades.begin(), unidades.end(),
                    [](const UdPrecio &a, const UdPrecio &b) {
                      return a.precioEfectivo < b.precioEfectivo;
                    });
          QMap<double, double> ahorroPorIva;
          const double factor = pr.descuentoPct / 100.0;
          for (int i = 0; i < udsConDto && i < unidades.size(); ++i) {
            ahorroPorIva[unidades[i].iva] += unidades[i].precioEfectivo * factor;
          }
          const QString pref =
              QString("PROMO %1a ud -%2%: ")
                  .arg(pr.unidadDescuento)
                  .arg(QString::number(pr.descuentoPct, 'g', 4));
          promoAplicada = insertarDescuentoPorIva(ahorroPorIva, pref, pr);
          if (promoAplicada) {
            unidadesConsumidas = udsConDto;
          }
        }
      }
    } else if (pr.tipo == QLatin1String("COMBO")) {
      // Calcular cuántas veces completas se cumple el combo con las líneas elegibles
      QMap<QString, double> qtyPorCod;
      QMap<QString, double> precioUdPorCod;
      QMap<QString, double> ivaPorCod;
      for (int idx : idxsElegibles) {
        const LineaBase &lb = lineas[idx];
        qtyPorCod[lb.cod] += lb.cantidad;
        precioUdPorCod[lb.cod] = lb.totalLinea / lb.cantidad;
        ivaPorCod[lb.cod] = lb.iva;
      }

      int combos = std::numeric_limits<int>::max();
      for (const auto &req : pr.disparadores) {
        if (req.cantidad <= 0.0) {
          continue;
        }
        const int veces =
            static_cast<int>(std::floor(qtyPorCod.value(req.cod, 0.0) / req.cantidad));
        combos = qMin(combos, veces);
      }
      if (tieneLimite && combos != std::numeric_limits<int>::max()) {
        combos = qMin(combos, restantes);
      }

      if (combos >= 1 && combos != std::numeric_limits<int>::max()) {
        QMap<double, double> sumaPorIva;
        double sumaNormal = 0.0;
        for (const auto &req : pr.disparadores) {
          const double aporte =
              precioUdPorCod.value(req.cod, 0.0) * req.cantidad * combos;
          sumaPorIva[ivaPorCod.value(req.cod, 0.0)] += aporte;
          sumaNormal += aporte;
        }

        double ahorroTotal = 0.0;
        if (pr.precioFijo > 0.0) {
          ahorroTotal = qMax(0.0, sumaNormal - (pr.precioFijo * combos));
        } else if (pr.descuentoPct > 0.0) {
          ahorroTotal = sumaNormal * (pr.descuentoPct / 100.0);
        } else if (pr.descuentoImp > 0.0) {
          ahorroTotal = qMin(sumaNormal, pr.descuentoImp * combos);
        }
        ahorroTotal = redondear(ahorroTotal, 2);

        if (ahorroTotal > 0.0 && sumaNormal > 0.0) {
          // Repartir el ahorro proporcionalmente por tramo de IVA ajustando el residuo
          QMap<double, double> ahorroPorIva;
          double acumulado = 0.0;
          double ivaMayor = sumaPorIva.firstKey();
          double maxSuma = -1.0;
          for (auto it = sumaPorIva.constBegin(); it != sumaPorIva.constEnd();
               ++it) {
            const double cuota =
                redondear(ahorroTotal * (it.value() / sumaNormal), 2);
            ahorroPorIva[it.key()] = cuota;
            acumulado += cuota;
            if (it.value() > maxSuma) {
              maxSuma = it.value();
              ivaMayor = it.key();
            }
          }
          const double residuo = redondear(ahorroTotal - acumulado, 2);
          if (qAbs(residuo) >= 0.005) {
            ahorroPorIva[ivaMayor] =
                redondear(ahorroPorIva[ivaMayor] + residuo, 2);
          }
          promoAplicada = insertarDescuentoPorIva(
              ahorroPorIva, QStringLiteral("COMBO: "), pr);
          if (promoAplicada) {
            unidadesConsumidas = combos;
          }
        }
      }
    } else if (pr.tipo == QLatin1String("REGALO")) {
      if (!pr.regalos.isEmpty()) {
        QMap<QString, double> qtyPorCod;
        for (int idx : idxsElegibles) {
          const LineaBase &lb = lineas[idx];
          qtyPorCod[lb.cod] += lb.cantidad;
        }

        int veces = std::numeric_limits<int>::max();
        for (const auto &req : pr.disparadores) {
          if (req.cantidad <= 0.0) {
            continue;
          }
          const int v = static_cast<int>(
              std::floor(qtyPorCod.value(req.cod, 0.0) / req.cantidad));
          veces = qMin(veces, v);
        }
        if (tieneLimite && veces != std::numeric_limits<int>::max()) {
          veces = qMin(veces, restantes);
        }

        if (veces >= 1 && veces != std::numeric_limits<int>::max()) {
          const bool usarPreciosLocales =
              conf && conf->getUsarPreciosLocales();
          for (const auto &reg : pr.regalos) {
            QSqlQuery qR(db);
            if (usarPreciosLocales) {
              qR.prepare(
                  "SELECT a.descripcion, a.iva, "
                  "COALESCE(pt.pvp, a.pvp) FROM articulos a "
                  "LEFT JOIN precios_tienda pt ON pt.cod_articulo = a.cod "
                  "WHERE a.cod = ?");
            } else {
              qR.prepare("SELECT descripcion, iva, pvp FROM articulos "
                         "WHERE cod = ?");
            }
            qR.addBindValue(reg.cod);
            if (!qR.exec() || !qR.next()) {
              continue;
            }
            const QString descReg =
                QString("[REGALO] %1").arg(qR.value(0).toString()).left(50);
            const double ivaReg = qR.value(1).toDouble();
            const double pvpReg = qR.value(2).toDouble();
            const int cantReg = qMax(1, int(std::round(reg.cantidad * veces)));
            const double totalReg = redondear(
                pvpReg * cantReg * (1.0 - reg.descuentoRegalo / 100.0), 2);
            if (insertarLineaAuto(db, ordenTicket, reg.cod, descReg, cantReg,
                                  ivaReg, pvpReg, reg.descuentoRegalo, totalReg,
                                  QStringLiteral("REGALO_AUTO"), pr.uuid)) {
              promoAplicada = true;
            }
          }
          if (promoAplicada) {
            unidadesConsumidas = veces;
          }
        }
      }
    }

    if (promoAplicada) {
      // Guardar unidades_consumidas una sola vez por promoción en el ticket
      registrarConsumoPromo(db, ordenTicket, pr.uuid, unidadesConsumidas);
      aplicadas.append(pr.nombre);
      if (!pr.acumulable) {
        for (int idx : idxsElegibles) {
          lineasBloqueadas.insert(lineas[idx].id);
        }
      }
    }
  }

  return aplicadas;
}

bool MotorPromociones::confirmarConsumoTicket(const QString &conexion,
                                              int ordenTicket) {
  if (ordenTicket <= 0) {
    return true;
  }
  QSqlDatabase db = QSqlDatabase::database(conexion);
  if (!db.isOpen()) {
    return false;
  }

  QSqlQuery qSum(db);
  qSum.prepare("SELECT promo_uuid, SUM(unidades_consumidas) "
               "FROM tpv_lineas_promo "
               "WHERE orden = ? "
               "GROUP BY promo_uuid "
               "HAVING SUM(unidades_consumidas) > 0");
  qSum.addBindValue(ordenTicket);
  if (!qSum.exec()) {
    qWarning() << "MotorPromociones::confirmarConsumoTicket error:"
               << qSum.lastError().text();
    return false;
  }

  bool ok = true;
  while (qSum.next()) {
    const QString promoUuid = qSum.value(0).toString();
    const int consumidas = qSum.value(1).toInt();
    if (promoUuid.isEmpty() || consumidas <= 0) {
      continue;
    }

    // Actualiza el contador global y desactiva automáticamente la promoción al
    // alcanzar o superar limite_unidades (propagado entre tiendas vía SyncManager).
    QSqlQuery qUpd(db);
    qUpd.prepare(
        "UPDATE promociones "
        "SET unidades_usadas = unidades_usadas + ?, "
        "    activa = CASE "
        "               WHEN limite_unidades > 0 AND (unidades_usadas + ?) >= limite_unidades THEN 0 "
        "               ELSE activa "
        "             END "
        "WHERE uuid = ?");
    qUpd.addBindValue(consumidas);
    qUpd.addBindValue(consumidas);
    qUpd.addBindValue(promoUuid);
    if (!qUpd.exec()) {
      qWarning() << "MotorPromociones::confirmarConsumoTicket UPDATE error:"
                 << qUpd.lastError().text();
      ok = false;
    }
  }
  return ok;
}
