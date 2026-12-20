#ifndef MOTORPROMOCIONES_H
#define MOTORPROMOCIONES_H

#include <QList>
#include <QString>
#include <QStringList>

/**
 * @brief Motor de evaluación de promociones y utilidades de Packs para el TPV.
 *
 * - Packs: consulta si un artículo es un pack compuesto, devuelve sus
 *   componentes y calcula cuántas unidades completas de pack hay disponibles
 *   en stock a partir del lote de cada componente.
 * - Promociones: recalcula de forma idempotente `lineasticket_tmp` apoyándose
 *   en la tabla auxiliar local `tpv_lineas_promo` (sin alterar el esquema de
 *   9 columnas de `lineasticket_tmp`).
 */
class MotorPromociones {
public:
  /// Componente individual dentro de un artículo-pack.
  struct ComponentePack {
    QString codComponente;   ///< Código EAN/interno del componente
    QString descripcion;     ///< Descripción del componente
    double cantidad = 1.0;   ///< Unidades requeridas por cada pack
    double stockActual = 0.0; ///< Stock actual sumado de lotes locales
  };

  /// Devuelve true si el artículo está marcado con es_pack = 1.
  static bool esArticuloPack(const QString &conexion,
                             const QString &codArticulo);

  /// Devuelve los componentes configurados en articulo_packs para el pack dado.
  static QList<ComponentePack> obtenerComponentesPack(const QString &conexion,
                                                      const QString &codPack);

  /// Calcula el stock disponible de packs completos: floor(min(stock / cant)).
  /// Devuelve -1 si el artículo no es pack o no tiene componentes.
  static int calcularStockDisponiblePack(const QString &conexion,
                                         const QString &codPack);

  /// Indica si idLineaTmp es una línea automática (REGALO_AUTO o DTO_AUTO).
  static bool esLineaAutoPromo(const QString &conexion, int idLineaTmp);

  /// Elimina los metadatos locales de promociones de un ticket temporal.
  static void limpiarRegistrosTicket(const QString &conexion, int ordenTicket);

  /// Elimina el metadato local de una línea temporal concreta.
  static void eliminarRegistroLinea(const QString &conexion, int idLineaTmp);

  /**
   * @brief Recalcula de forma idempotente las promociones sobre un ticket temporal.
   *
   * Restaura primero los precios/descuentos originales y elimina las líneas
   * automáticas previas; después evalúa las promociones vigentes hoy
   * ("yyyy-MM-dd") disponibles para la tienda local ordenadas por prioridad.
   *
   * @param conexion    Nombre de la conexión Qt a la BD local.
   * @param ordenTicket Número de orden en `lineasticket_tmp`.
   * @param idCliente   ID del cliente asignado al ticket (<= 1 = contado).
   * @return Lista de nombres de promociones aplicadas en el ticket.
   */
  static QStringList recalcularTicket(const QString &conexion, int ordenTicket,
                                      int idCliente);

  /**
   * @brief Confirma en BD el consumo de usos/unidades de un ticket cobrado.
   *
   * Suma `unidades_consumidas` agrupadas por `promo_uuid` a
   * `promociones.unidades_usadas`. Si la promoción tiene `limite_unidades > 0`
   * y se alcanza o supera el límite, la desactiva automáticamente (`activa = 0`)
   * para que SyncManager propague el cierre a todas las tiendas.
   */
  static bool confirmarConsumoTicket(const QString &conexion, int ordenTicket);
};

#endif // MOTORPROMOCIONES_H
