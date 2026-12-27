#ifndef DIALOGPROMOCIONES_H
#define DIALOGPROMOCIONES_H

#include "base_datos.h"
#include "configuracion.h"

#include <QDialog>
#include <QList>
#include <QMap>
#include <QString>

extern Configuracion *conf;

namespace Ui {
class DialogPromociones;
}

/**
 * @brief Ventana de gestión de promociones multi-tienda (solo Administrador).
 *
 * Permite crear, editar, duplicar, activar/desactivar y eliminar promociones de
 * cualquier tipo (descuento %, descuento en €, precio fijo, NxM, 2ª/Nª unidad
 * con descuento, regalo de uno o varios productos, combo/pack promocional y
 * escalado por cantidad), así como configurar en qué tiendas están disponibles.
 */
class DialogPromociones : public QDialog {
  Q_OBJECT

public:
  explicit DialogPromociones(QWidget *parent = nullptr);
  ~DialogPromociones();

  /// Selecciona y carga en el editor la promoción identificada por su UUID.
  void seleccionarPromocion(const QString &promoUuid);

  /// Inicia un alta nueva pre-rellenando el artículo indicado como disparador.
  void iniciarNuevaPromocionParaArticulo(const QString &codArticulo);

  /// Devuelve el nombre legible en español para un código de tipo de promoción.
  static QString nombreLegibleTipo(const QString &tipo);

  /// Genera un texto breve y legible con la regla de la promoción.
  static QString resumenRegla(const QString &tipo, double cantidadMin, int lleva,
                              int paga, int unidadDto, double descuentoPct,
                              double descuentoImp, double precioFijo,
                              int numRegalos = 0);

  /// Devuelve el texto descriptivo de las tiendas donde aplica una promoción.
  static QString textoTiendasPromocion(const QString &promoUuid,
                                       bool todasTiendas,
                                       const QString &conexion);

  /// Devuelve el estado textual de una promoción ("Vigente", "Programada", "Agotada", etc.).
  static QString estadoPromocion(bool activa, const QString &fechaInicio,
                                 const QString &fechaFin,
                                 int limiteUnidades = 0,
                                 int unidadesUsadas = 0);

private slots:
  void on_lineEditBuscar_textChanged(const QString &text);
  void on_comboBoxFiltroTipo_currentIndexChanged(int index);
  void on_comboBoxFiltroEstado_currentIndexChanged(int index);
  void on_comboBoxFiltroTienda_currentIndexChanged(int index);
  void on_tableWidgetPromociones_itemSelectionChanged();

  void on_pushButtonNueva_clicked();
  void on_pushButtonDuplicar_clicked();
  void on_pushButtonToggleActiva_clicked();
  void on_pushButtonEliminar_clicked();
  void on_pushButtonGuardar_clicked();

  void on_comboBoxTipo_currentIndexChanged(int index);
  void on_checkBoxSinFechas_toggled(bool checked);
  void on_checkBoxLimitarUnidades_toggled(bool checked);
  void on_pushButtonResetUsadas_clicked();
  void on_checkBoxTodasTiendas_toggled(bool checked);
  void on_pushButtonMarcarTodasTiendas_clicked();
  void on_pushButtonDesmarcarTodasTiendas_clicked();

  void on_pushButtonAnadirArticulo_clicked();
  void on_pushButtonAnadirPorEtiqueta_clicked();
  void on_pushButtonEditarCantArticulo_clicked();
  void on_pushButtonQuitarArticulo_clicked();
  void on_pushButtonAnadirRegalo_clicked();
  void on_pushButtonEditarRegalo_clicked();
  void on_pushButtonQuitarRegalo_clicked();

  void actualizarResumenUI();

private:
  /// Datos en memoria de una fila de artículo disparador o regalo.
  struct ArticuloPromo {
    QString uuid;          ///< UUID existente en promocion_articulos (vacío si es nuevo)
    QString codArticulo;   ///< Código del artículo
    QString descripcion;   ///< Descripción para mostrar en tabla
    double pvp = 0.0;      ///< PVP actual orientativo
    double cantidad = 1.0; ///< Cantidad requerida o de regalo
    double descuentoRegalo = 100.0; ///< % de descuento aplicado si rol == REGALO
  };

  Ui::DialogPromociones *ui;
  baseDatos base;
  QString m_promoUuidActual;            ///< UUID en edición (vacío si es alta nueva)
  int m_unidadesUsadasActual = 0;       ///< Contador global de usos/unidades consumidas
  bool m_cargando = false;              ///< Evita disparar cambios mientras se puebla la UI
  bool m_errorCargaArticulos = false;   ///< Bloquea guardado si falló la carga de promocion_articulos
  QList<ArticuloPromo> m_disparadores;  ///< Lista de artículos disparadores en edición
  QList<ArticuloPromo> m_regalos;       ///< Lista de artículos de regalo en edición
  QMap<int, QString> m_nombresTiendas;  ///< Cache id_tienda -> nombre para la tabla

  void configurarCombos();
  void configurarTablas();
  void cargarTiendas();
  void cargarListaPromociones(const QString &uuidSeleccionar = QString());
  void cargarPromocionEnEditor(const QString &promoUuid);
  void limpiarEditor();
  void actualizarVisibilidadParametros();
  void actualizarEtiquetaUnidadesUsadas();
  void refrescarTablaDisparadores();
  void refrescarTablaRegalos();
  bool seleccionarArticuloDialogo(QString &codOut, QString &descOut, double &pvpOut);
  bool guardarPromocion();
  void marcarEstadoTiendas(bool marcar);
};

#endif // DIALOGPROMOCIONES_H
