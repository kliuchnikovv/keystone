// Bottom sheets and modal dialogs: the app's way of asking for something that does not
// fit on the screen — a colour, a confirmation, a form.
import { type ReactNode, useRef, useEffect } from 'react';
import { Animated } from 'react-native';
import {
  Modal,
  Platform,
  Pressable,
  ScrollView,
  StyleSheet,
  Text,
  View,
  useWindowDimensions,
 } from './kit';
import { useKeyboardInset } from '../hooks/useKeyboardInset';
import { useTheme } from './theme';

export interface SheetProps {
  visible: boolean;
  title?: string;
  onCancel(): void;
  children: ReactNode;
}

/** A sheet that rises from the bottom over a dimmed screen. */
export function Sheet({ visible, title, onCancel, children }: SheetProps) {
  const t = useTheme();
  const inset = useKeyboardInset();
  const { height } = useWindowDimensions();
  const maxHeight = Math.max(200, Math.min(height * 0.78, height - inset - 24));

  const backdropAnim = useRef(new Animated.Value(0)).current;
  const slideAnim = useRef(new Animated.Value(height)).current;

  useEffect(() => {
    if (visible) {
      slideAnim.setValue(height);
      Animated.parallel([
        Animated.timing(backdropAnim, { toValue: 1, duration: 220, useNativeDriver: true }),
        Animated.timing(slideAnim, { toValue: 0, duration: 300, useNativeDriver: true }),
      ]).start();
    } else {
      backdropAnim.setValue(0);
      slideAnim.setValue(height);
    }
  }, [visible, height]);

  if (!visible) return null;
  return (
    <Modal visible transparent animationType="none" onRequestClose={onCancel}>
      {/* Backdrop — fades in independently */}
      <Animated.View
        style={[StyleSheet.absoluteFill, styles.backdrop, { opacity: backdropAnim }]}
        pointerEvents="none"
      />
      {/* Tap on the empty area behind the sheet closes it */}
      <Pressable style={StyleSheet.absoluteFill} onPress={onCancel} accessibilityLabel="Close" />
      {/* Sheet slides up */}
      <View pointerEvents="box-none" style={StyleSheet.absoluteFill}>
        <Animated.View
          style={[
            styles.sheet,
            {
              backgroundColor: t.surface,
              borderColor: t.border,
              maxHeight,
              bottom: inset,
              transform: [{ translateY: slideAnim }],
            },
          ]}
        >
          <View style={[styles.grabber, { backgroundColor: t.border }]} />
          {title ? <Text style={[styles.title, { color: t.text }]}>{title}</Text> : null}
          <ScrollView
            style={styles.body}
            contentContainerStyle={styles.bodyInner}
            keyboardShouldPersistTaps="handled"
            keyboardDismissMode={Platform.OS === 'ios' ? 'interactive' : 'on-drag'}
            showsVerticalScrollIndicator={false}
          >
            {children}
          </ScrollView>
        </Animated.View>
      </View>
    </Modal>
  );
}

/** A row of a sheet: plain text, a hairline between the rows, the last one without. */
export function SheetRow({ label, tone = 'normal', onPress, a11y, last, glyph }: {
  label: string;
  tone?: 'normal' | 'danger';
  onPress(): void;
  a11y?: string;
  last?: boolean;
  /** An icon in front of the name. */
  glyph?: ReactNode;
}) {
  const t = useTheme();
  return (
    <Pressable
      accessibilityRole="button"
      accessibilityLabel={a11y ?? label}
      onPress={onPress}
      style={[styles.sheetRow, { borderBottomColor: t.border, borderBottomWidth: last ? 0 : StyleSheet.hairlineWidth }]}
    >
      {glyph ? <View style={styles.sheetRowIcon}>{glyph}</View> : null}
      <Text style={{ color: tone === 'danger' ? t.bad : t.text, fontSize: 15 }}>{label}</Text>
    </Pressable>
  );
}

export interface ConfirmDialogProps {  visible: boolean;
  title: string;
  body: string;
  confirmLabel: string;
  /**
   * A code the person is meant to read character by character against another
   * screen. Its own line, in a monospace face: buried in a sentence it is
   * neither comparable nor noticed, and an unread code makes the check theatre.
   */
  code?: string;
  /** The confirm button turns red for destructive acts. */
  danger?: boolean;
  onConfirm(): void;
  onCancel(): void;
}

/** A dialog that says what will happen, in words, before it happens. */
export function ConfirmDialog({ visible, title, body, confirmLabel, code, danger, onConfirm, onCancel }: ConfirmDialogProps) {
  const t = useTheme();
  if (!visible) return null;
  return (
    <Modal visible={visible} transparent animationType="fade" onRequestClose={onCancel}>
      <Pressable style={[StyleSheet.absoluteFill, styles.backdrop]} onPress={onCancel} accessibilityLabel="Close the dialog" />
      <View style={styles.dialogWrap}>
        <View style={[styles.dialog, { backgroundColor: t.surface, borderColor: t.border }]}>
          <Text style={[styles.dialogTitle, { color: t.text }]}>{title}</Text>
          <Text style={[styles.dialogBody, { color: t.muted }]}>{body}</Text>
          {code !== undefined && (
            <Text selectable style={[styles.dialogCode, { color: t.text }]}>{code}</Text>
          )}
          <View style={styles.dialogActions}>
            <Pressable
              accessibilityRole="button"
              accessibilityLabel={confirmLabel}
              onPress={onConfirm}
              style={[styles.dialogButton, danger ? { borderColor: t.bad } : { backgroundColor: t.primary, borderColor: t.primary }]}
            >
              <Text style={{ color: danger ? t.bad : t.onPrimary, fontWeight: '600', fontSize: 15 }}>{confirmLabel}</Text>
            </Pressable>
            <Pressable
              accessibilityRole="button"
              accessibilityLabel="Cancel"
              onPress={onCancel}
              style={[styles.dialogButton, { backgroundColor: t.secondaryBg, borderColor: t.secondaryBorder }]}
            >
              <Text style={{ color: t.text, fontWeight: '600', fontSize: 15 }}>Cancel</Text>
            </Pressable>
          </View>
        </View>
      </View>
    </Modal>
  );
}

const styles = StyleSheet.create({
  backdrop: { backgroundColor: 'rgba(0,0,0,0.35)' },
  sheet: {
    position: 'absolute',
    left: 0,
    right: 0,
    bottom: 0,
    borderTopLeftRadius: 24,
    borderTopRightRadius: 24,
    borderWidth: 1,
    padding: 20,
    paddingBottom: 34,
  },
  grabber: { width: 36, height: 4, borderRadius: 2, alignSelf: 'center', marginBottom: 14 },
  body: { flexShrink: 1 },
  bodyInner: { paddingBottom: 8 },
  title: { fontSize: 17, fontWeight: '700' },
  sheetRowIcon: { marginRight: 12 },
  sheetRow: { flexDirection: 'row', alignItems: 'center', gap: 10, paddingVertical: 13 },
  dialogWrap: { flex: 1, alignItems: 'center', justifyContent: 'center', padding: 24 },
  dialog: { width: '100%', maxWidth: 380, borderRadius: 20, borderWidth: 1, padding: 20 },
  dialogTitle: { fontSize: 17, fontWeight: '700' },
  dialogBody: { fontSize: 13.5, marginTop: 6, lineHeight: 1.45 },
  dialogCode: { fontFamily: 'monospace', fontSize: 16, letterSpacing: 1, marginTop: 8, textAlign: 'center' },
  dialogActions: { marginTop: 18, gap: 8 },
  dialogButton: { alignItems: 'center', paddingVertical: 12, borderRadius: 14, borderWidth: 1 },
});
