#ifndef GESTORETIQUETASCATALOGO_H
#define GESTORETIQUETASCATALOGO_H

#include <QList>
#include <QSet>
#include <QSqlDatabase>
#include <QString>
#include <QStringList>

/**
 * @brief Representa una etiqueta transversal de catálogo (sincronizable con WooCommerce).
 */
struct EtiquetaCatalogo {
  QString uuid;
  QString nombre;
  QString slug;
  QString claveCanonica;
  QString grupo;
  QString colorHex;
  bool visibleWeb = true;
  int wcTagId = 0;
  bool activo = true;
  int numArticulos = 0;
  int numAlias = 0;
};

/**
 * @brief Representa un sinónimo / alias normalizado que apunta a una etiqueta principal.
 */
struct AliasEtiqueta {
  QString uuid;
  QString etiquetaUuid;
  QString alias;
  QString aliasCanonico;
  bool activo = true;
};

/**
 * @brief Tipo de coincidencia encontrada por el sistema anti-duplicados.
 */
enum class TipoCoincidenciaEtiqueta {
  Ninguna,
  Exacta,        ///< Coincide exactamente su clave_canonica con una etiqueta activa
  Alias,         ///< Coincide su clave_canonica con un alias registrado
  SimilarLexica  ///< Similitud léxica alta (errata, singular/plural o tokens equivalentes)
};

/**
 * @brief Resultado de comprobar si una etiqueta propuesta ya existe o es equivalente.
 */
struct CoincidenciaEtiqueta {
  TipoCoincidenciaEtiqueta tipo = TipoCoincidenciaEtiqueta::Ninguna;
  EtiquetaCatalogo etiqueta;
  QString aliasCoincidente;
  double similitud = 0.0; // Rango 0.0 .. 1.0
};

/**
 * @brief Par de etiquetas candidatas a ser duplicadas.
 */
struct ParDuplicadoEtiqueta {
  EtiquetaCatalogo origen;
  EtiquetaCatalogo destino;
  double similitud = 0.0; // Rango 0.0 .. 1.0
  QString motivo;
};

/**
 * @brief Lógica central de etiquetas de catálogo, normalización canónica,
 *        alias/sinónimos, detección léxica de duplicados y fusión transaccional.
 */
class GestorEtiquetasCatalogo {
public:
  /// @brief Grupos sugeridos por defecto para organizar las etiquetas.
  static QStringList gruposPorDefecto();

  /// @brief Normaliza un texto a su clave canónica (minúsculas, sin tildes ni signos,
  ///        espacios colapsados y singularización ligera en español).
  static QString normalizarClaveCanonica(const QString &texto);

  /// @brief Genera un slug compatible con URLs y WooCommerce (ASCII en minúsculas con guiones).
  static QString generarSlug(const QString &texto);

  /// @brief Calcula la distancia de edición de Levenshtein entre dos cadenas.
  static int distanciaLevenshtein(const QString &a, const QString &b);

  /// @brief Calcula la similitud léxica combinada (Levenshtein + Jaccard de tokens) en [0, 1].
  static double similitudLexica(const QString &a, const QString &b);

  /// @brief Busca si el texto propuesto coincide de forma exacta, por alias o por similitud léxica.
  static CoincidenciaEtiqueta buscarCoincidencia(
      QSqlDatabase db, const QString &texto,
      const QString &uuidExcluir = QString(), double umbralLexico = 0.78);

  /// @brief Lista etiquetas de catálogo con filtros opcionales y contadores de uso.
  static QList<EtiquetaCatalogo> listarEtiquetas(
      QSqlDatabase db, const QString &filtroTexto = QString(),
      const QString &grupo = QString(), int filtroWeb = -1,
      bool incluirInactivas = false);

  /// @brief Obtiene una etiqueta por su UUID.
  static EtiquetaCatalogo obtenerEtiquetaPorUuid(QSqlDatabase db,
                                                 const QString &uuid);

  /// @brief Lista todos los grupos presentes en BD unidos a los sugeridos por defecto.
  static QStringList listarGrupos(QSqlDatabase db);

  /// @brief Crea una etiqueta nueva (o reactiva una desactivada con la misma clave_canonica).
  static bool crearEtiqueta(QSqlDatabase db, const QString &nombre,
                            const QString &grupo, const QString &colorHex,
                            bool visibleWeb, int idTiendaOrigen,
                            QString *uuidOut = nullptr,
                            QString *errorOut = nullptr);

  /// @brief Actualiza los datos de una etiqueta existente.
  static bool actualizarEtiqueta(QSqlDatabase db, const QString &uuid,
                                 const QString &nombre, const QString &grupo,
                                 const QString &colorHex, bool visibleWeb,
                                 QString *errorOut = nullptr);

  /// @brief Baja lógica (activo = 0) para que SyncManager propague el borrado entre tiendas.
  static bool desactivarEtiqueta(QSqlDatabase db, const QString &uuid,
                                 QString *errorOut = nullptr);

  /// @brief Lista los alias activos de una etiqueta.
  static QList<AliasEtiqueta> listarAlias(QSqlDatabase db,
                                          const QString &etiquetaUuid);

  /// @brief Añade o reactiva un alias apuntando a una etiqueta principal.
  static bool agregarAlias(QSqlDatabase db, const QString &etiquetaUuid,
                           const QString &alias, int idTiendaOrigen,
                           QString *errorOut = nullptr);

  /// @brief Da de baja lógica un alias (activo = 0).
  static bool eliminarAlias(QSqlDatabase db, const QString &aliasUuid,
                            QString *errorOut = nullptr);

  /// @brief Analiza las etiquetas activas y devuelve pares con similitud >= umbral.
  static QList<ParDuplicadoEtiqueta> detectarPosiblesDuplicados(
      QSqlDatabase db, double umbralLexico = 0.72);

  /// @brief Fusiona la etiqueta origen dentro de destino de forma atómica:
  ///        mueve artículos, reasigna alias, añade el nombre de origen como alias
  ///        y desactiva la etiqueta origen.
  static bool fusionarEtiquetas(QSqlDatabase db, const QString &uuidOrigen,
                                const QString &uuidDestino, int idTiendaOrigen,
                                QString *errorOut = nullptr);

  /// @brief Devuelve los wc_tag_id activos y visibles en web asignados a un artículo.
  static QList<int> obtenerWcTagIdsArticulo(QSqlDatabase db,
                                            const QString &cod);

  /// @brief Lista todas las etiquetas de catálogo activas asignadas a un artículo.
  static QList<EtiquetaCatalogo> listarEtiquetasArticulo(QSqlDatabase db,
                                                         const QString &cod);

  /// @brief Asigna (o reactiva) una etiqueta de catálogo a un artículo.
  static bool asignarEtiquetaArticulo(QSqlDatabase db, const QString &cod,
                                      const QString &etiquetaUuid,
                                      int idTiendaOrigen,
                                      QString *errorOut = nullptr);

  /// @brief Quita (baja lógica activo = 0) una etiqueta de un artículo.
  static bool quitarEtiquetaArticulo(QSqlDatabase db, const QString &cod,
                                     const QString &etiquetaUuid,
                                     int idTiendaOrigen,
                                     QString *errorOut = nullptr);

  /// @brief Devuelve el conjunto de códigos de artículo que tienen asignada la etiqueta.
  static QSet<QString> listarCodigosConEtiqueta(QSqlDatabase db,
                                                const QString &etiquetaUuid);

  /// @brief Guarda el ID remoto de WooCommerce (wc_tag_id) en una etiqueta local.
  static bool actualizarWcTagId(QSqlDatabase db, const QString &uuid,
                                int wcTagId, QString *errorOut = nullptr);

  /// @brief Enlaza o importa un tag procedente de WooCommerce pasando por
  ///        wc_tag_id -> clave_canonica -> etiqueta_alias antes de crear nada nuevo.
  ///        accionOut recibe "enlazada", "alias", "creada" o "omitida".
  static bool sincronizarTagRemoto(QSqlDatabase db, int wcTagId,
                                   const QString &nombre, const QString &slug,
                                   int idTiendaOrigen,
                                   QString *accionOut = nullptr,
                                   QString *errorOut = nullptr);

private:
  /// @brief Quita tildes/diacríticos Unicode dejando texto ASCII básico cuando aplica.
  static QString quitarDiacriticos(const QString &texto);

  /// @brief Singularización ligera por token para términos habituales en español.
  static QString singularizarTokenEs(const QString &token);
};

#endif // GESTORETIQUETASCATALOGO_H

